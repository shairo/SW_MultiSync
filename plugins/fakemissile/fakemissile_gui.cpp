#define NOMINMAX
#include "fakemissile_gui_logic.h"
#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace fakemissile_gui {
namespace {
constexpr wchar_t className[] = L"SWMultiSync.FakeMissile";
unsigned liveViews = 0;
// A host from before host.confirm is shorter: its missing functions are zero in the copy, and no question is asked.
bool host_has_confirm(const SwPluginGuiHost& h) {
    return h.size >= offsetof(SwPluginGuiHost, confirm) + sizeof(h.confirm) && h.confirm != nullptr;
}

// staleTicks has no field on this screen (the ini and config.set still carry it); it is the last setting.
constexpr Item editors[] = {enableBox, trailEdit, depthEdit, shipBox};
constexpr unsigned editorCount = _countof(editors);
static_assert(stale == editorCount && settingCount == editorCount + 1);
struct Placement { int x, y, w, h; };
constexpr Placement positions[] = {
    {18,10,-330,25},{18,36,-330,20},{-290,15,270,32},
    {28,76,318,28},{28,104,318,26},{28,132,318,40},{28,174,318,22},
    {28,199,160,26},{190,199,96,26},{288,199,20,26},{310,199,48,26},
    {28,228,318,22},{28,253,160,26},{190,253,96,26},{288,253,20,26},{310,253,48,26},{28,281,318,38},
    {28,322,318,26},{28,350,318,39},
    // 確定 right under the settings (with its Enter hint beside it), 既定に戻す below it (2026-12-16, user).
    // The Enter hint is one line, centred on the 確定 button (a two-line hint hung below the button).
    {28,392,126,30},{162,397,184,20},{28,426,126,30},{28,459,318,20},{28,481,318,34},
    {390,76,-418,28},{390,108,130,23},{528,108,-548,23},
    {390,135,86,25},{482,135,86,25},{574,135,86,25},
    {390,181,130,23},{528,181,-548,23},
    {390,208,86,25},{482,208,86,25},{574,208,86,25},{390,237,-418,40},{390,279,-418,22},
    {390,308,130,23},{528,308,-548,23},
    {390,335,86,25},{482,335,86,25},{574,335,86,25},{666,335,86,25},
    {390,364,-418,42},{390,421,-418,72}
};
static_assert(_countof(positions) == itemCount);
bool pill(unsigned item) {
    return item == overall || (item >= providerFirst && item <= providerLast) ||
        (item >= ordersFirst && item <= ordersLast) || (item >= applyFirst && item <= applyLast);
}
bool wrapping(unsigned item) {
    switch (item) {
    case subtitle: case enableHelp: case depthHelp: case shipHelp: case enterHelp:
    case feedback: case counts: case totals: case statusHelp: return true;
    default: return false;
    }
}
bool heading(unsigned item) { return item == title || item == settingsTitle || item == statusTitle; }
bool edit(unsigned item) { return item == trailEdit || item == depthEdit; }
bool check_box(unsigned item) { return item == enableBox || item == shipBox; }
bool saved(const char* message) { return message == changed || message == savedPending || message == savedOffline; }
std::wstring wide(const std::string& value) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), (int)value.size(), nullptr, 0);
    std::wstring result(n, L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), (int)value.size(), result.data(), n);
    return result;
}
std::string narrow(const std::wstring& value) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, value.data(), (int)value.size(), nullptr, 0, nullptr, nullptr);
    std::string result(n, '\0');
    if (n) WideCharToMultiByte(CP_UTF8, 0, value.data(), (int)value.size(), result.data(), n, nullptr, nullptr);
    return result;
}
std::wstring window_text(HWND hwnd) {
    const int length = GetWindowTextLengthW(hwnd);
    std::wstring text(length + 1, L'\0');
    text.resize(GetWindowTextW(hwnd, text.data(), length + 1));
    return text;
}
std::string slice(const SwText& t) {
    if (t.size < sizeof t || !t.data || t.bytes > SWPLUGIN_GUI_MAX_REPLY_BYTES) return {};
    return std::string(t.data, t.bytes);
}

struct View;
LRESULT CALLBACK control_proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
LRESULT CALLBACK panel_proc(HWND, UINT, WPARAM, LPARAM);

struct Control {
    HWND window = nullptr;
    RECT rect{};
    std::wstring label, tip;
    bool active = false;
    Tone tone = gray;
};
struct View {
    HWND window = nullptr, tooltip = nullptr;
    SwPluginGuiHost host{};
    SwPluginGuiLayout layout{};
    HINSTANCE module = nullptr;
    Control controls[itemCount];
    Values values{};
    std::array<bool, settingCount> dirty{};
    Model model;
    bool connected = false, visible = false, valid = false, busy = false, refreshPending = false;
    bool confirming = false;   // the host's question for 既定に戻す is open
    bool assigning = false, layingOut = false;
    int width = -1, height = -1, scrollY = 0, contentHeight = 0, leftExtra = 0, rightExtra = 0, headExtra = 0;
    int wheel = 0, tracked = -1;

    int scale(int n) const { return MulDiv(n, layout.dpi ? layout.dpi : 96, 96); }
    RECT bounds(Placement p, int w) const {
        if (p.x < 0) p.x += w;
        if (p.w < 0) p.w += w;
        return {scale(p.x), scale(p.y) - scrollY, scale(p.x + p.w), scale(p.y + p.h) - scrollY};
    }
    bool can_send() const { return connected && visible && IsWindowVisible(window) && valid && !busy && !refreshPending; }

    void repaint(unsigned i) {
        if (!layingOut && visible && IsWindowVisible(window))
            RedrawWindow(window, &controls[i].rect, nullptr,
                RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }

    static std::wstring grouped(HDC dc, std::wstring label, int width) {
        size_t lineStart = 0;
        size_t boundary = label.find(L'・');
        while (boundary != std::wstring::npos) {
            const size_t next = label.find(L'・', boundary + 1);
            const size_t end = next == std::wstring::npos ? label.size() : next + 1;
            RECT extent{};
            DrawTextW(dc, label.c_str() + lineStart, (int)(end - lineStart), &extent,
                DT_CALCRECT | DT_NOPREFIX | DT_SINGLELINE);
            if (extent.right > width) {
                label.insert(boundary + 1, L"\r\n");
                lineStart = boundary + 3;
                boundary = next == std::wstring::npos ? next : next + 2;
            } else boundary = next;
        }
        return label;
    }
    void label(unsigned i, const std::string& value) {
        auto next = wide(value);
        if ((i == counts || i == totals) && width > 0) {
            HDC dc = GetDC(window);
            const auto old = SelectObject(dc, layout.font);
            const auto rect = controls[i].rect;
            next = grouped(dc, std::move(next), rect.right - rect.left);
            SelectObject(dc, old);
            ReleaseDC(window, dc);
        }
        auto& c = controls[i];
        if (next == c.label) return;
        c.label = std::move(next);
        if (!pill(i)) SetWindowTextW(c.window, c.label.c_str());
        repaint(i);
    }
    TOOLINFOW tool(unsigned i, bool tracking) const {
        TOOLINFOW t{};
        t.cbSize = TTTOOLINFOW_V2_SIZE; t.hwnd = window;
        t.uFlags = tracking ? TTF_TRACK | TTF_ABSOLUTE : TTF_IDISHWND | TTF_SUBCLASS;
        t.uId = tracking ? (UINT_PTR)i + 1 : (UINT_PTR)controls[i].window;
        t.lpszText = LPSTR_TEXTCALLBACKW;
        return t;
    }
    void close_tip() {
        if (tracked < 0) return;
        auto t = tool(tracked, true);
        SendMessageW(tooltip, TTM_TRACKACTIVATE, FALSE, (LPARAM)&t);
        tracked = -1;
    }
    void open_tip(unsigned i) {
        close_tip();
        if (!pill(i) || !visible || controls[i].tip.empty()) return;
        RECT rect{};
        GetWindowRect(controls[i].window, &rect);
        auto t = tool(i, true);
        SendMessageW(tooltip, TTM_TRACKPOSITION, 0, MAKELPARAM(rect.left, rect.bottom));
        SendMessageW(tooltip, TTM_TRACKACTIVATE, TRUE, (LPARAM)&t);
        tracked = i;
    }
    void tip_text(NMTTDISPINFOW& notification) {
        unsigned index = itemCount;
        if (notification.uFlags & TTF_IDISHWND) {
            for (unsigned i = 0; i < itemCount; ++i)
                if ((UINT_PTR)controls[i].window == notification.hdr.idFrom) { index = i; break; }
        } else if (notification.hdr.idFrom > 0 && notification.hdr.idFrom <= itemCount) {
            index = (unsigned)notification.hdr.idFrom - 1;
        }
        if (index < itemCount) notification.lpszText = controls[index].tip.data();
    }
    void badge(unsigned i, const char* caption, bool active, Tone tone, const std::string& tip) {
        auto& c = controls[i];
        const auto next = wide(tip);
        if (next != c.tip) {
            c.tip = next;
            if (tracked == (int)i) open_tip(i);
            else SendMessageW(tooltip, TTM_UPDATE, 0, 0);
        }
        const auto captionWide = wide(caption);
        if (c.active == active && c.tone == tone && c.label == captionWide) return;
        c.active = active; c.tone = tone;
        c.label = captionWide;
        if (window_text(c.window) != c.label) SetWindowTextW(c.window, c.label.c_str());
        repaint(i);
    }
    void paint_badge(const DRAWITEMSTRUCT& draw) const {
        const auto& c = controls[draw.CtlID - 1];
        constexpr COLORREF backgrounds[] = {RGB(233,236,239), RGB(212,237,218), RGB(255,243,205), RGB(248,215,218)};
        constexpr COLORREF colors[] = {RGB(73,80,87), RGB(21,87,36), RGB(133,100,4), RGB(114,28,36)};
        HBRUSH bg = CreateSolidBrush(c.active ? backgrounds[c.tone] : RGB(248,249,250));
        FillRect(draw.hDC, &draw.rcItem, bg);
        DeleteObject(bg);
        HBRUSH border = CreateSolidBrush(c.active ? colors[c.tone] : RGB(233,236,239));
        FrameRect(draw.hDC, &draw.rcItem, border);
        DeleteObject(border);
        RECT textRect = draw.rcItem;
        InflateRect(&textRect, -scale(4), -scale(2));
        const auto old = SelectObject(draw.hDC, layout.font);
        SetBkMode(draw.hDC, TRANSPARENT);
        SetTextColor(draw.hDC, c.active ? colors[c.tone] : RGB(173,181,189));
        DrawTextW(draw.hDC, c.label.c_str(), -1, &textRect, DT_NOPREFIX | DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        SelectObject(draw.hDC, old);
        if (draw.itemState & ODS_FOCUS) DrawFocusRect(draw.hDC, &textRect);
    }

    void render() {
        // The subtitle is laid out from its own text (one line, as on the WebMap screen), so a new
        // version text lays the view out again; other updates never move controls.
        const bool relayout = width > 0 && wide(model.subtitle) != controls[subtitle].label;
        label(subtitle, model.subtitle);
        badge(overall, badges[model.overall].label, true,
            model.overall == unavailable && model.incomplete ? gray : badges[model.overall].tone, model.overall_tip());
        for (unsigned i = 0; i < _countof(badges); ++i) {
            unsigned item = i < waiting ? providerFirst + i : i < stopped ? ordersFirst + i - waiting : applyFirst + i - stopped;
            int stage = i < waiting ? model.provider : i < stopped ? model.orders : model.correction;
            badge(item, badges[i].label, stage == (int)i,
                i == unavailable && model.providerMissing ? gray : badges[i].tone, model.tip(stage, i));
        }
        label(counts, model.orderCounts); label(age, model.age); label(totals, model.totals);
        if (relayout) reflow(true);
    }
    void restore(unsigned index) {
        dirty[index] = false;
        HWND hwnd = controls[editors[index]].window;
        const auto& value = values[index];
        if (check_box(editors[index])) {
            const WPARAM checked = value == "1" ? BST_CHECKED : BST_UNCHECKED;
            if ((WPARAM)SendMessageW(hwnd, BM_GETCHECK, 0, 0) != checked) SendMessageW(hwnd, BM_SETCHECK, checked, 0);
        } else {
            const auto text = wide(value.empty() ? dash : value);
            if (window_text(hwnd) != text) {
                assigning = true;
                SetWindowTextW(hwnd, text.c_str());
                assigning = false;
            }
        }
        show_pending();
    }
    void restore_all(bool discard) {
        for (unsigned i = 0; i < editorCount; ++i) if (discard || !dirty[i]) restore(i);
    }
    // 未確定 marks and the 確定 button follow the unsent number edits. Enabling is the same rule as the edits.
    void show_pending() {
        label(trailPending, dirty[trail] ? pendingText : "");
        label(depthPending, dirty[depth] ? pendingText : "");
        enable_controls();
    }
    // Not disabled while a change is being sent: the call is synchronous (nothing else runs meanwhile, and
    // `busy` refuses re-entry), and disabling the control the user is pressing would swallow the click.
    void enable_controls() {
        const bool enable = connected && valid && !refreshPending;
        for (Item i : editors) if ((IsWindowEnabled(controls[i].window) != FALSE) != enable)
            EnableWindow(controls[i].window, enable);
        if ((IsWindowEnabled(controls[defaults].window) != FALSE) != enable)
            EnableWindow(controls[defaults].window, enable);
        const bool confirmable = enable && (dirty[trail] || dirty[depth]);
        if ((IsWindowEnabled(controls[confirm].window) != FALSE) != confirmable)
            EnableWindow(controls[confirm].window, confirmable);
    }
    // One IPC call for one setting (or the bulk defaults). The reply updates the confirmed values and refreshPending.
    Feedback transmit(unsigned index, const std::string& value) {
        const std::string request = index == settingCount ? defaults_request : set_request(index, value);
        std::array<char, SWPLUGIN_GUI_MAX_REPLY_BYTES> reply{};
        uint32_t size = 0;
        const SwText input{sizeof(SwText), (uint32_t)request.size(), request.c_str()};
        const SwResult result = host.call_ipc(host.gui_context, &input, reply.data(), (uint32_t)reply.size(), &size);
        const auto response = mutation_feedback(size <= reply.size() ? std::string(reply.data(), size) : "",
            result, index, values);
        refreshPending = response.unknown;
        return response;
    }
    // 既定に戻す asks first (host.confirm). いいえ sends nothing and changes nothing: the unsent numbers stay 未確定.
    // A host without the question sends at once. A reset that cannot be sent is not asked about.
    void reset_all() {
        if (!can_send()) return;
        const HWND focused = GetFocus();
        if (host_has_confirm(host)) {
            static const char message[] = u8"すべての設定を既定の値に戻します。よろしいですか？";
            const SwText text{ sizeof(SwText), (uint32_t)(sizeof message - 1), message };
            uint32_t accepted = 0;
            confirming = true;
            const SwResult rc = host.confirm(host.gui_context, &text, &accepted);
            confirming = false;
            restore_focus(focused);   // the question may have taken the focus; the focus stays where the user had it
            if (rc != SWPLUGIN_OK || accepted != 1) return;
        }
        mutate(settingCount, {});   // checks can_send() again: the question may have been answered after a disconnect
    }
    // Puts the focus back on `focused` unless the user has moved it to another enabled control of the screen.
    void restore_focus(HWND focused) {
        if (!focused || !IsChild(window, focused) || !visible || !IsWindowEnabled(focused)) return;
        const HWND now = GetFocus();
        if (now && now != focused && IsWindowEnabled(now)) return;
        if (now != focused) SetFocus(focused);
    }
    // A number edit (index < editorCount, still dirty) stays 未確定 with its typed text unless the save succeeds.
    void mutate(unsigned index, const std::string& value) {
        if (!can_send()) return;
        busy = true;
        label(feedback, inProgress);
        HWND focused = GetFocus();
        const auto response = transmit(index, value);
        const bool ok = saved(response.message);
        if (ok && index < editorCount) dirty[index] = false;
        restore_all(index == settingCount && ok);
        busy = false;
        show_pending();
        restore_focus(focused);
        label(feedback, response.message);
        if (response.refresh) host.request_refresh(host.gui_context);
    }
    // 確定: sends every unsent number in screen order. A value that is out of range or not a number is not
    // sent; its 未確定 stays and the others still go. The first refused or unknown send stops the rest: that
    // edit keeps its typed text and 未確定 (so 確定 can send it again), and the edits after it stay 未確定 and
    // unsent. A value equal to the confirmed one is only cleared.
    void confirm_values() {
        if (busy || !can_send()) return;
        std::vector<std::pair<unsigned, std::string>> queue;
        bool invalid = false;
        for (unsigned index = 0; index < editorCount; ++index) {
            if (!edit(editors[index]) || !dirty[index]) continue;
            const std::string normalized = input_value(narrow(window_text(controls[editors[index]].window)), index);
            if (normalized.empty()) invalid = true;
            else if (normalized == values[index]) dirty[index] = false;
            else queue.emplace_back(index, normalized);
        }
        busy = true;
        label(feedback, inProgress);
        HWND focused = GetFocus();
        Feedback last{};
        HWND sentEdit = nullptr;
        bool failed = false, refresh = false;
        for (const auto& [index, value] : queue) {
            sentEdit = controls[editors[index]].window;
            last = transmit(index, value);
            refresh = refresh || last.refresh;
            if (!saved(last.message)) { failed = true; break; }
            dirty[index] = false;   // only a saved edit leaves 未確定
        }
        busy = false;
        restore_all(false);
        show_pending();
        // 確定 keeps the focus while unsent edits remain. Once it has disabled itself, the focus goes to the
        // edit that was sent last (never to 既定に戻す, which asks before it sends).
        if (focused == controls[confirm].window && !IsWindowEnabled(focused))
            focused = sentEdit ? sentEdit : controls[trailEdit].window;
        restore_focus(focused);
        label(feedback, failed ? last.message : invalid ? invalidNumber : queue.empty() ? "" : last.message);
        if (refresh) host.request_refresh(host.gui_context);
    }
    // Enter in a number edit sends that edit only. Leaving the edit, or the screen, sends nothing.
    void commit(unsigned index) {
        if (!dirty[index] || busy || !can_send()) return;   // hidden: the value and its mark stay (see set_visible)
        const std::string normalized = input_value(narrow(window_text(controls[editors[index]].window)), index);
        if (normalized.empty()) { label(feedback, invalidNumber); return; }
        if (normalized == values[index]) { dirty[index] = false; restore(index); }
        else mutate(index, normalized);   // a refused or failed save keeps the typed text and 未確定
    }
    void command(unsigned id, unsigned code) {
        if (busy || confirming || assigning || id == 0 || id > itemCount) return;
        unsigned i = id - 1;
        if (i == defaults && code == BN_CLICKED) { reset_all(); return; }
        if (i == confirm && code == BN_CLICKED) { confirm_values(); return; }
        for (unsigned index = 0; index < editorCount; ++index) {
            if (editors[index] != i) continue;
            if (check_box(i) && code == BN_CLICKED) {
                if (can_send()) mutate(index, SendMessageW(controls[i].window, BM_GETCHECK, 0, 0) == BST_CHECKED ? "1" : "0");
                else restore(index);
            } else if (edit(i) && code == EN_CHANGE && can_send()) {
                dirty[index] = true;
                label(feedback, "");
                show_pending();
            }
        }
    }
    void update(const SwPluginGuiSnapshot& snapshot) {
        if (!connected) return;
        Values next{};
        valid = config_snapshot(slice(snapshot.plugin_config_json), next);
        if (valid) { values = std::move(next); refreshPending = false; }
        else values = {};
        restore_all(!valid);
        enable_controls();
        // Settings are saved with or without the server; only the live status needs a running server.
        model = evaluate(slice(snapshot.plugin_status_json), (snapshot.flags & SWPLUGIN_GUI_SNAPSHOT_HOOKED) != 0);
        // Without the server the change is only saved; it applies when the server starts (same wording as WebMap).
        label(saveHelp, (snapshot.flags & SWPLUGIN_GUI_SNAPSHOT_HOOKED) != 0
            ? "変更はすぐに効き、自動で保存されます。" : "変更は自動で保存されます。サーバーの起動時に反映されます。");
        render();
    }
    void set_connection(bool next) {
        if (connected == next) return;
        connected = next;
        if (!connected) {
            valid = refreshPending = false;
            values = {};
            restore_all(true);
            enable_controls();
            close_tip();
            label(feedback, "");
            model = evaluate({}, false);
            render();
        }
    }
    bool create_controls() {
        INITCOMMONCONTROLSEX common{sizeof common, ICC_WIN95_CLASSES};
        InitCommonControlsEx(&common);
        tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, module, nullptr);
        if (!tooltip) return false;
        for (unsigned i = 0; i < itemCount; ++i) {
            DWORD style = WS_CHILD | WS_VISIBLE;
            DWORD ex = 0;
            const wchar_t* cls = L"STATIC";
            if (edit(i)) {
                cls = L"EDIT"; style |= WS_TABSTOP | ES_AUTOHSCROLL; ex = WS_EX_CLIENTEDGE;
            } else if (check_box(i) || pill(i) || i == defaults || i == confirm) {
                cls = L"BUTTON"; style |= WS_TABSTOP;
                style |= check_box(i) ? BS_AUTOCHECKBOX : pill(i) ? BS_OWNERDRAW : BS_PUSHBUTTON;
            } else {
                style |= SS_NOPREFIX;
                if (!wrapping(i)) style |= SS_CENTERIMAGE;
                if (i == trailLabel) style |= SS_NOTIFY;
            }
            HWND hwnd = CreateWindowExW(ex, cls, L"", style, 0, 0, 0, 0, window,
                (HMENU)(UINT_PTR)(i + 1), module, nullptr);
            if (!hwnd) return false;
            controls[i].window = hwnd;
            if ((style & WS_TABSTOP) && !SetWindowSubclass(hwnd, control_proc, i + 1, (DWORD_PTR)this)) return false;
            if (pill(i) || i == trailLabel || i == trailEdit) {
                auto hover = tool(i, false);
                if (!SendMessageW(tooltip, TTM_ADDTOOLW, 0, (LPARAM)&hover)) { SetLastError(ERROR_INVALID_DATA); return false; }
                if (pill(i)) {
                    auto tracking = tool(i, true);
                    if (!SendMessageW(tooltip, TTM_ADDTOOLW, 0, (LPARAM)&tracking)) { SetLastError(ERROR_INVALID_PARAMETER); return false; }
                }
            }
        }
        label(title, "ミサイル噴煙補正");
        label(settingsTitle, "補正の設定"); label(statusTitle, "補正の状態");
        label(followTitle, "追従"); label(parkTitle, "待機");
        label(trailUnit, "m"); label(depthUnit, "m");
        label(enableBox, settings[enabled].label); label(enableHelp, settings[enabled].help);
        label(trailLabel, settings[trail].label);
        label(depthLabel, settings[depth].label); label(depthHelp, settings[depth].help);
        label(shipBox, settings[underShip].label); label(shipHelp, settings[underShip].help);
        controls[trailLabel].tip = controls[trailEdit].tip = wide(settings[trail].help);
        label(defaults, "既定に戻す"); label(confirm, confirmText);
        label(enterHelp, "Enter キーでも送れます");
        label(saveHelp, "変更はすぐに効き、自動で保存されます。");
        label(providerTitle, "WebMap との接続"); label(providerHelp, "命令の受け取り口");
        label(ordersTitle, "アドオンからの命令"); label(ordersHelp, "噴煙をどこへ動かすか");
        label(applyTitle, "補正"); label(applyHelp, "プレイヤーへの見え方");
        label(statusHelp, "札にカーソルを当てると理由が出ます。噴煙補正を無効にすると、補正をすぐに解除して元の見え方に戻します。");
        model = evaluate({}, false);
        render(); restore_all(true); enable_controls();
        return true;
    }

    int measured(HDC dc, unsigned i, const std::wstring& text, int available) const {
        if (text.empty()) return 0;
        RECT rect{0, 0, available, 0};
        DrawTextW(dc, text.c_str(), -1, &rect,
            DT_CALCRECT | DT_NOPREFIX | (wrapping(i) ? DT_WORDBREAK : DT_SINGLELINE));
        return rect.bottom;
    }
    void position() {
        int w = MulDiv(width, 96, layout.dpi ? layout.dpi : 96);
        std::array<Placement, itemCount> placed;
        std::copy(std::begin(positions), std::end(positions), placed.begin());
        HDC dc = GetDC(window);
        HGDIOBJ original = SelectObject(dc, layout.font);
        int left = 0, right = 0;
        headExtra = 0;
        std::array<int, itemCount> extraHeight{};
        for (unsigned i = 0; i < itemCount; ++i) {
            auto& p = placed[i];
            const RECT area = bounds(p, w);
            const int available = (std::max)(1, (int)(area.right - area.left));
            SelectObject(dc, heading(i) ? layout.heading_font : layout.font);
            int needed = measured(dc, i, controls[i].label, available);

            const auto sample = [&](const std::string& value) {
                auto text = wide(value);
                if (i == counts || i == totals) text = grouped(dc, std::move(text), available);
                needed = (std::max)(needed, measured(dc, i, text, available));
            };
            switch (i) {
            case counts:
                // Each kind can reach 128 in a separate snapshot.
                sample(order_text({"128", "0", "0"})); sample(order_text({"0", "128", "0"}));
                sample(order_text({"0", "0", "128"})); sample(order_text({"42", "43", "43"}));
                break;
            case totals: sample("補正中の車両 128 台・失敗 18,446,744,073,709,551,615 回"); break;
            case age: sample("最後の命令 2,147,483,647 tick 前"); break;
            case feedback: sample(uncertain); sample(writeFailed); sample(invalidNumber); sample(rejected); break;
            case trailPending: case depthPending: sample(pendingText); break;
            }

            if (pill(i)) needed += 2 * scale(2);
            if (edit(i) || i == defaults || i == confirm) needed = (std::max)(needed, measured(dc, i, L"0", available) + scale(6));
            // Edge rounding can shift by one pixel when an earlier row grows.
            const int dpi = layout.dpi ? layout.dpi : 96;
            while ((int64_t)(p.h + extraHeight[i]) * dpi / 96 < needed) ++extraHeight[i];
        }
        placed[title].h += extraHeight[title];
        placed[subtitle].y += extraHeight[title];
        placed[subtitle].h += extraHeight[subtitle];
        const int overallOverflow = placed[overall].y + placed[overall].h + extraHeight[overall] - 64;
        placed[overall].h += extraHeight[overall];
        headExtra = (std::max)(extraHeight[title] + extraHeight[subtitle], overallOverflow);
        for (unsigned first = settingsTitle; first < itemCount;) {
            const int y = placed[first].y;
            unsigned end = first + 1;
            int growth = extraHeight[first];
            while (end < itemCount && placed[end].y == y) {
                growth = (std::max)(growth, extraHeight[end]);
                ++end;
            }
            int& offset = first >= statusTitle ? right : left;
            for (unsigned i = first; i < end; ++i) {
                placed[i].y += headExtra + offset;
                placed[i].h += growth;
            }
            offset += growth;
            first = end;
        }
        SelectObject(dc, original); ReleaseDC(window, dc);
        leftExtra = left; rightExtra = right;
        contentHeight = scale(520 + headExtra + (std::max)(left, right));
        scrollY = (std::clamp)(scrollY, 0, (std::max)(0, contentHeight - height));
        for (unsigned i = 0; i < itemCount; ++i) controls[i].rect = bounds(placed[i], w);
    }
    void place() {
        for (auto& c : controls) {
            const auto& r = c.rect;
            SetWindowPos(c.window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    void set_scroll_info() {
        SCROLLINFO info{sizeof info, SIF_RANGE | SIF_PAGE | SIF_POS};
        info.nMax = (std::max)(0, contentHeight - 1);
        info.nPage = (UINT)(std::max)(0, height);
        info.nPos = scrollY;
        SetScrollInfo(window, SB_VERT, &info, TRUE);
    }
    void reflow(bool force = false) {
        if (layingOut || !controls[statusHelp].window || !layout.font || !layout.heading_font) return;
        RECT client{}; GetClientRect(window, &client);
        if (!force && width == client.right && height == client.bottom) return;
        layingOut = true;
        width = client.right; height = client.bottom;
        position(); set_scroll_info();
        GetClientRect(window, &client);
        if (width != client.right || height != client.bottom) {
            width = client.right; height = client.bottom;
            position(); set_scroll_info();
        }
        SendMessageW(tooltip, TTM_SETMAXTIPWIDTH, 0, scale(420));
        place();
        label(counts, model.orderCounts);
        label(totals, model.totals);
        layingOut = false;
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    void scroll_to(int next) {
        next = (std::clamp)(next, 0, (std::max)(0, contentHeight - height));
        const int delta = scrollY - next;
        if (!delta) return;
        close_tip();
        scrollY = next;
        for (auto& control : controls) OffsetRect(&control.rect, 0, delta);
        set_scroll_info();
        place();
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    void scroll(unsigned code) {
        SCROLLINFO info{sizeof info, SIF_TRACKPOS};
        switch (code) {
        case SB_LINEUP: scroll_to(scrollY - scale(24)); break;
        case SB_LINEDOWN: scroll_to(scrollY + scale(24)); break;
        case SB_PAGEUP: scroll_to(scrollY - height); break;
        case SB_PAGEDOWN: scroll_to(scrollY + height); break;
        case SB_TOP: scroll_to(0); break;
        case SB_BOTTOM: scroll_to(contentHeight); break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION:
            if (GetScrollInfo(window, SB_VERT, &info)) scroll_to(info.nTrackPos);
            break;
        }
    }
    void focus(unsigned i) {
        const auto rect = controls[i].rect;
        if (rect.top < 0) scroll_to(scrollY + rect.top);
        else if (rect.bottom > height) scroll_to(scrollY + rect.bottom - height);
        open_tip(i);
    }
    void paint(HDC dc) const {
        RECT client{}; GetClientRect(window, &client);
        HBRUSH surface = CreateSolidBrush(RGB(248,249,250));
        HBRUSH white = (HBRUSH)GetStockObject(WHITE_BRUSH);
        HBRUSH border = CreateSolidBrush(RGB(222,226,230));
        FillRect(dc, &client, surface);
        int w = MulDiv(client.right, 96, layout.dpi ? layout.dpi : 96);
        const Placement frames[] = {{12,8,w-24,56+headExtra}, {12,66+headExtra,350,450+leftExtra},
            {374,66+headExtra,w-386,450+rightExtra}};
        for (const auto& frame : frames) {
            const RECT rect = bounds(frame, w);
            FillRect(dc, &rect, white);
            FrameRect(dc, &rect, border);
        }
        DeleteObject(border); DeleteObject(surface);
    }
};

LRESULT CALLBACK control_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    try {
        auto& self = *reinterpret_cast<View*>(ref);
        const unsigned item = (unsigned)id - 1;
        switch (msg) {
        case WM_GETDLGCODE:
            if (edit(item) && lp && (wp == VK_RETURN || wp == VK_ESCAPE)) return DLGC_WANTMESSAGE;
            break;
        case WM_KEYDOWN:
            if (edit(item) && (wp == VK_RETURN || wp == VK_ESCAPE)) {
                for (unsigned i = 0; i < editorCount; ++i) if (editors[i] == item) {
                    if (wp == VK_RETURN) self.commit(i);
                    else { self.restore(i); self.label(feedback, ""); }
                }
                return 0;
            }
            if (!edit(item)) {
                if (wp == VK_PRIOR) { self.scroll(SB_PAGEUP); return 0; }
                if (wp == VK_NEXT) { self.scroll(SB_PAGEDOWN); return 0; }
                if (pill(item) && wp == VK_UP) { self.scroll(SB_LINEUP); return 0; }
                if (pill(item) && wp == VK_DOWN) { self.scroll(SB_LINEDOWN); return 0; }
            }
            break;
        case WM_CHAR:
            if (edit(item) && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
            break;
        case WM_SETFOCUS: self.focus(item); break;
        // Leaving a control sends nothing and keeps the unsent numbers: they go only with Enter or 確定.
        case WM_KILLFOCUS: self.close_tip(); break;
        case WM_MOUSEWHEEL: return SendMessageW(self.window, msg, wp, lp);
        case WM_NCDESTROY: RemoveWindowSubclass(hwnd, control_proc, id); break;
        }
    } catch (...) { OutputDebugStringW(L"FakeMissile GUI control callback failed.\n"); }
    return DefSubclassProc(hwnd, msg, wp, lp);
}
LRESULT CALLBACK panel_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    try {
        auto* view = reinterpret_cast<View*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            view = static_cast<View*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            view->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)view);
        }
        if (!view) return DefWindowProcW(hwnd, msg, wp, lp);
        switch (msg) {
        case WM_CREATE: return view->create_controls() ? 0 : -1;
        case WM_SIZE: view->reflow(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(hwnd, &paint);
            view->paint(dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            for (Item i : {trailEdit, depthEdit}) {
                if (view->controls[i].window == (HWND)lp) return DefWindowProcW(hwnd, msg, wp, lp);
            }
            // The 未確定 mark is drawn in the yellow of the 補正 tone so that an unsent number stands out.
            SetTextColor((HDC)wp, view->controls[trailPending].window == (HWND)lp || view->controls[depthPending].window == (HWND)lp
                ? RGB(133,100,4) : RGB(73,80,87));
            SetBkMode((HDC)wp, TRANSPARENT);
            return (LRESULT)GetStockObject(NULL_BRUSH);
        case WM_DRAWITEM:
            view->paint_badge(*reinterpret_cast<DRAWITEMSTRUCT*>(lp)); return TRUE;
        case WM_NOTIFY: {
            auto& notification = *reinterpret_cast<NMHDR*>(lp);
            if (notification.hwndFrom == view->tooltip && notification.code == TTN_GETDISPINFOW)
                view->tip_text(*reinterpret_cast<NMTTDISPINFOW*>(lp));
            return 0;
        }
        case WM_COMMAND: view->command(LOWORD(wp), HIWORD(wp)); return 0;
        case WM_VSCROLL: view->scroll(LOWORD(wp)); return 0;
        case WM_MOUSEWHEEL: {
            view->wheel += GET_WHEEL_DELTA_WPARAM(wp);
            const int steps = view->wheel / WHEEL_DELTA;
            view->wheel %= WHEEL_DELTA;
            view->scroll_to(view->scrollY - view->scale(72) * steps);
            return 0;
        }
        case WM_SHOWWINDOW:
            if (!wp) view->close_tip();   // hiding keeps the unsent numbers
            break;
        case WM_DESTROY:
            view->visible = false;
            if (view->tooltip) { DestroyWindow(view->tooltip); view->tooltip = nullptr; }
            return 0;
        }
    } catch (...) {
        OutputDebugStringW(L"FakeMissile GUI window callback failed.\n");
        if (msg == WM_CREATE) return -1;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void SWPLUGIN_CALL layout_view(void* context, const SwPluginGuiLayout* layout) {
    if (!context || !layout || layout->size < sizeof *layout) return;
    try {
        auto& v = *static_cast<View*>(context);
        const bool changed = v.layout.dpi != layout->dpi || v.layout.font != layout->font ||
            v.layout.heading_font != layout->heading_font;
        v.layout = *layout;
        for (unsigned i = 0; i < itemCount; ++i) {
            const auto font = heading(i) ? layout->heading_font : layout->font;
            const auto hwnd = v.controls[i].window;
            if ((HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0) != font) SendMessageW(hwnd, WM_SETFONT, (WPARAM)font, FALSE);
        }
        if ((HFONT)SendMessageW(v.tooltip, WM_GETFONT, 0, 0) != layout->font)
            SendMessageW(v.tooltip, WM_SETFONT, (WPARAM)layout->font, FALSE);
        v.reflow(changed);
    } catch (...) { OutputDebugStringW(L"FakeMissile GUI layout failed.\n"); }
}
SwResult SWPLUGIN_CALL create(const SwPluginGuiCreate* input, SwPluginGuiView* output) {
    if (!input || input->size < sizeof *input || !input->parent || !input->module || !input->host ||
        input->host->size < offsetof(SwPluginGuiHost, confirm) || !input->host->call_ipc || !input->host->request_refresh ||
        !output || output->size < sizeof *output) return SWPLUGIN_E_INVALID;
    std::unique_ptr<View> view(new (std::nothrow) View);
    if (!view) return SWPLUGIN_E_INTERNAL;
    if (!liveViews) {
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof cls; cls.lpfnWndProc = panel_proc; cls.hInstance = input->module;
        cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); cls.lpszClassName = className;
        if (!RegisterClassExW(&cls)) return SWPLUGIN_E_INTERNAL;
    }
    view->module = input->module;
    // Copies only what the host has (an older host is shorter than this header's struct); the rest stays zero.
    std::memcpy(&view->host, input->host, (std::min)(static_cast<size_t>(input->host->size), sizeof view->host));
    HWND child = CreateWindowExW(WS_EX_CONTROLPARENT, className, L"", WS_CHILD | WS_VSCROLL,
        0, 0, input->layout.width_px, input->layout.height_px, input->parent, nullptr, input->module, view.get());
    if (!child) {
        const DWORD error = GetLastError();
        if (!liveViews) UnregisterClassW(className, input->module);
        SetLastError(error);
        return SWPLUGIN_E_INTERNAL;
    }
    ++liveViews;
    layout_view(view.get(), &input->layout);
    output->child = child; output->view_context = view.release();
    return SWPLUGIN_OK;
}
void SWPLUGIN_CALL update(void* context, const SwPluginGuiSnapshot* snapshot) {
    try {
        if (context && snapshot && snapshot->size >= sizeof *snapshot) static_cast<View*>(context)->update(*snapshot);
    } catch (...) { OutputDebugStringW(L"FakeMissile GUI update failed.\n"); }
}
void SWPLUGIN_CALL set_visible(void* context, uint32_t visible) {
    try {
        if (!context) return;
        auto& v = *static_cast<View*>(context);
        if (v.visible == (visible != 0)) return;
        v.visible = visible != 0;
        // Hiding (a tab switch) keeps the unsent numbers and their 未確定 marks; only the tip closes.
        if (!v.visible) {
            v.close_tip();
            SendMessageW(v.tooltip, TTM_POP, 0, 0);
        }
        ShowWindow(v.window, visible ? SW_SHOWNA : SW_HIDE);
        if (visible) RedrawWindow(v.window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    } catch (...) { OutputDebugStringW(L"FakeMissile GUI visibility update failed.\n"); }
}
void SWPLUGIN_CALL set_connected(void* context, uint32_t connected) {
    try { if (context) static_cast<View*>(context)->set_connection(connected != 0); }
    catch (...) { OutputDebugStringW(L"FakeMissile GUI connection update failed.\n"); }
}
void SWPLUGIN_CALL destroy(void* context) {
    std::unique_ptr<View> view(static_cast<View*>(context));
    if (!view) return;
    view->visible = false;
    view->close_tip();
    DestroyWindow(view->window);
    if (!--liveViews) UnregisterClassW(className, view->module);
}
}
SwResult init(SwPluginGuiApi* out) {
    if (!out || out->size < sizeof *out) return SWPLUGIN_E_INVALID;
    SwPluginGuiApi api{};
    api.size = sizeof api; api.required_major = SWPLUGIN_GUI_ABI_MAJOR; api.required_minor = SWPLUGIN_GUI_ABI_MINOR;
    api.plugin_id = {sizeof(SwText), sizeof(id) - 1, id};
    api.plugin_version = version;
    api.create = create; api.layout = layout_view; api.update = update; api.set_visible = set_visible;
    api.set_connected = set_connected; api.destroy = destroy;
    *out = api;
    return SWPLUGIN_OK;
}
}
