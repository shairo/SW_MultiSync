#include "webmap_version.h"
#include "../../src/pluginapi/swplugin_gui.h"
#include "webmap_gui_logic.h"
#include <commctrl.h>
#include <cstddef>
#include <cstring>
#include <algorithm>
#include <new>
#include <string>
#include <vector>

namespace webmap_gui {
namespace {

// A host from before host.confirm is shorter: its missing functions are zero in the copy, and no question is asked.
bool host_has_confirm(const SwPluginGuiHost& h) {
    return h.size >= offsetof(SwPluginGuiHost, confirm) + sizeof(h.confirm) && h.confirm != nullptr;
}

std::wstring W(const std::string& text) {
    if (text.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring value((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), &value[0], n);
    return value;
}

constexpr wchar_t kClassName[] = L"SWMultiSyncWebMapGuiV1";
constexpr int kKindBase = 4100;
constexpr int kDeprecatedBase = 4200;
constexpr int kResetId = 4300;
constexpr int kPillBase = 4400;
constexpr int kMessageId = 4500;
constexpr int kPillCount = 14;
constexpr wchar_t kDeprecatedReason[] = L"有人車両は、MultiSync が搭乗プレイヤーの位置を配信するため、通常はチェック不要です。ミサイルや無人機は、WebMap の位置で補います。";
constexpr wchar_t kIntro[] = L"チェックした種類の遠くの車両を、WebMap の位置で補います。すべて外すと、WebMap の位置の使用を止めます。";
constexpr wchar_t kFooter[] = L"状態の札にカーソルを当てると、理由が表示されます。ゲームのアップデートなどで連携が動かなくなった場合は、連携プラグインの作者 @sk7z までご連絡ください。";

struct PillInfo { int stage, choice; };
const PillInfo kPillInfo[kPillCount] = {
    {0,0},{0,1},{0,2},{0,3},
    {1,0},{1,1},{1,2},
    {2,0},{2,1},{2,2},{2,3},
    {3,0},{3,1},{3,2}
};
bool g_classRegistered = false;
LONG g_liveViews = 0;

struct View {
    HWND window = nullptr, tooltip = nullptr;
    HMODULE module = nullptr;
    HWND kind[kGuiKindCount]{};
    HWND deprecated[kGuiKindCount]{};   // only where kKindDeprecated[i]
    HWND pills[kPillCount]{};
    HWND reset = nullptr, overall = nullptr, title = nullptr, subtitle = nullptr;
    HWND instructions = nullptr, reason = nullptr, defaultText = nullptr, notice = nullptr;
    COLORREF feedbackColor = RGB(114,28,36);
    HWND settingsTitle = nullptr, statusTitle = nullptr, matchText = nullptr, feedback = nullptr, footer = nullptr;
    HWND stageLabels[4]{}, stageHelp[4]{}, stageNumbers[4]{};
    HWND kindCountLabel = nullptr;
    std::wstring pillTips[kPillCount];
    int pillDrawn[kPillCount] = {};   // look last drawn: 0 = never, -1 = inactive, tone + 1 = active
    int overallDrawn = 0;             // overall tone + 1 last drawn, 0 = never
    bool laidOut = false;
    std::wstring overallTip;
    std::wstring deprecTip;
    std::wstring resultMessage;
    Model model;
    SwPluginGuiHost host{};
    SwPluginGuiLayout layout{};
    uint32_t scrollY = 0;
    // Cards end at y = 516; the scroll content is 520, which fits the GUI plug-in area (about 525 px at 100 %) without scrolling.
    static constexpr int kCardTop = 66, kCardHeight = 450, kStageTop = 108, kStageStep = 78;
    int clientWidth = 0, clientHeight = 0, contentHeight = 520;
    bool connected = false, updating = false;
    bool hasPendingTarget = false, pendingValues[kGuiKindCount]{};

    int s(int logical) const { return MulDiv(logical, (int)(layout.dpi ? layout.dpi : 96), 96); }
    static int control_id(HWND h) { return GetDlgCtrlID(h); }
    HWND add_control(const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
            0, 0, 0, 0, window, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
        if (h) SendMessageW(h, WM_SETFONT, (WPARAM)layout.font, TRUE);
        return h;
    }
    void set_font(HWND h, HFONT font) { if (h) SendMessageW(h, WM_SETFONT, (WPARAM)font, TRUE); }
    // Edges are scaled separately, so neighbours that touch in logical px still touch in device px (no 1 px overlap at 125 %).
    void place(HWND h, int x, int y, int w, int height) {
        if (h) MoveWindow(h, s(x), s(y) - (int)scrollY, s(x + w) - s(x), s(y + height) - s(y), FALSE);   // every layout_controls() is followed by redraw()
    }
    // The labels are transparent (WM_CTLCOLORSTATIC returns NULL_BRUSH) over the cards this window
    // paints, so a label never erases its old text: the page repaints the background under it first
    // (the window has no WS_CLIPCHILDREN for that reason), then the children on top.
    void redraw(const RECT* area = nullptr) {
        if (window) RedrawWindow(window, area, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    }
    void set_text(HWND h, const std::wstring& text) {
        if (!h) return;
        int n = GetWindowTextLengthW(h); std::wstring old((size_t)n + 1, L'\0');
        if (n) GetWindowTextW(h, &old[0], n + 1); old.resize((size_t)n);
        if (old == text) return;
        SetWindowTextW(h, text.c_str()); redraw_control(h);
    }
    // Repaint the page background under one control, then the control (only what changed).
    void redraw_control(HWND h) {
        if (!h || !window) return;
        RECT r{}; GetWindowRect(h, &r); MapWindowPoints(HWND_DESKTOP, window, reinterpret_cast<POINT*>(&r), 2); redraw(&r);
    }
    void set_enabled(HWND h, bool enabled) {
        if (!h || (IsWindowEnabled(h) != FALSE) == enabled) return;
        EnableWindow(h, enabled ? TRUE : FALSE); redraw_control(h);
    }
    static COLORREF color(Tone tone, bool background) {
        if (background) {
            switch (tone) { case tone_green: return RGB(212,237,218); case tone_yellow: return RGB(255,243,205); case tone_red: return RGB(248,215,218); default: return RGB(233,236,239); }
        }
        switch (tone) { case tone_green: return RGB(21,87,36); case tone_yellow: return RGB(133,100,4); case tone_red: return RGB(114,28,36); default: return RGB(73,80,87); }
    }
    void create_tooltip(HWND tool, const wchar_t* text, UINT_PTR id) {
        if (!tooltip || !tool) return;
        TOOLINFOW ti{}; ti.cbSize = TTTOOLINFOW_V2_SIZE; ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = window; ti.uId = (UINT_PTR)tool; ti.lpszText = (LPWSTR)text; ti.lParam = (LPARAM)id;
        SendMessageW(tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
    void update_tooltip(HWND tool, const std::wstring& text) {
        if (!tooltip || !tool) return;
        TOOLINFOW ti{}; ti.cbSize = TTTOOLINFOW_V2_SIZE; ti.hwnd = window; ti.uId = (UINT_PTR)tool;
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS; ti.lpszText = (LPWSTR)text.c_str();
        SendMessageW(tooltip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
    }
    void show_keyboard_tip(HWND tool, bool show) {
        if (!tooltip || !tool) return;
        TOOLINFOW ti{}; ti.cbSize = TTTOOLINFOW_V2_SIZE; ti.hwnd = window; ti.uId = (UINT_PTR)tool;
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        if (show) {
            RECT r{}; GetWindowRect(tool, &r);
            SendMessageW(tooltip, TTM_TRACKPOSITION, 0, MAKELPARAM((r.left + r.right) / 2, r.bottom));
        }
        SendMessageW(tooltip, TTM_TRACKACTIVATE, show ? TRUE : FALSE, (LPARAM)&ti);
    }
    static LRESULT CALLBACK subclass_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
        View* self = reinterpret_cast<View*>(data);
        if (self && msg == WM_SETFOCUS) self->show_keyboard_tip(h, true);
        if (self && msg == WM_KILLFOCUS) self->show_keyboard_tip(h, false);
        return DefSubclassProc(h, msg, wp, lp);
    }
    void add_focus_tooltip(HWND tool) { if (tool) SetWindowSubclass(tool, subclass_proc, (UINT_PTR)tool, (DWORD_PTR)this); }

    bool create_controls() {
        tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
            WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            window, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!tooltip) return false;
        SendMessageW(tooltip, TTM_SETMAXTIPWIDTH, 0, s(420));
        title = add_control(L"STATIC", L"WebMap 連携", SS_LEFT | SS_CENTERIMAGE, 1);
        // The version comes from webmap_version.h, the same number swplugin_describe reports.
        const std::wstring versionText = L"連携プラグイン webmap.dll " + W(std::to_string(WEBMAP_VERSION_MAJOR) + "." +
            std::to_string(WEBMAP_VERSION_MINOR) + "." + std::to_string(WEBMAP_VERSION_PATCH));
        subtitle = add_control(L"STATIC", versionText.c_str(), SS_LEFT | SS_CENTERIMAGE, 2);
        overall = add_control(L"BUTTON", L"受信待ち", WS_TABSTOP | BS_OWNERDRAW, 3);
        add_focus_tooltip(overall);
        instructions = add_control(L"STATIC", kIntro, SS_LEFT, 4);
        std::wstring reasonText = L"非推奨の理由: "; reasonText += kDeprecatedReason;
        reason = add_control(L"STATIC", reasonText.c_str(), SS_LEFT, 5);
        deprecTip = kDeprecatedReason;
        // Created in screen order: the creation order is the Tab order.
        for (unsigned i = 0; i < kGuiKindCount; ++i) {
            int n = MultiByteToWideChar(CP_UTF8, 0, kKindLabels[i], -1, nullptr, 0);
            std::wstring label(n > 0 ? (size_t)n : 0, L'\0');
            if (n > 0) { MultiByteToWideChar(CP_UTF8, 0, kKindLabels[i], -1, &label[0], n); label.resize((size_t)n - 1); }
            kind[i] = add_control(L"BUTTON", label.c_str(), WS_TABSTOP | BS_AUTOCHECKBOX, kKindBase + (int)i);
            if (!kind[i]) return false;
            if (kKindDeprecated[i]) {
                deprecated[i] = add_control(L"STATIC", L"非推奨", SS_CENTER | SS_CENTERIMAGE | WS_BORDER, kDeprecatedBase + (int)i);
                create_tooltip(deprecated[i], deprecTip.c_str(), (UINT_PTR)(100 + i));
            }
        }
        {
            const std::wstring droneTip = W(kDroneTooltip);
            create_tooltip(kind[1], droneTip.c_str(), (UINT_PTR)200);
        }
        reset = add_control(L"BUTTON", L"既定に戻す", WS_TABSTOP | BS_PUSHBUTTON, kResetId);
        defaultText = add_control(L"STATIC", L"既定はミサイルと無人機", SS_LEFT | SS_CENTERIMAGE, 6);
        notice = add_control(L"STATIC", L"変更はすぐに効き、自動で保存されます。", SS_LEFT, 7);
        feedback = add_control(L"STATIC", L"", SS_LEFT, kMessageId);
        settingsTitle = add_control(L"STATIC", L"使う位置", SS_LEFT | SS_CENTERIMAGE, 8);
        statusTitle = add_control(L"STATIC", L"連携の状態", SS_LEFT | SS_CENTERIMAGE, 8);
        footer = add_control(L"STATIC", kFooter, SS_LEFT, 42);
        for (int i = 0; i < 4; ++i) {
            stageLabels[i] = add_control(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, 20 + i * 3);
            stageHelp[i] = add_control(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, 21 + i * 3);
            stageNumbers[i] = add_control(L"STATIC", L"", SS_RIGHT | SS_CENTERIMAGE, 22 + i * 3);
        }
        matchText = add_control(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, 40);
        kindCountLabel = add_control(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, 41);
        for (int i = 0; i < kPillCount; ++i) {
            pills[i] = add_control(L"BUTTON", L"", WS_TABSTOP | BS_OWNERDRAW, kPillBase + i);
            if (!pills[i]) return false;
            add_focus_tooltip(pills[i]);
        }
        for (int i = 0; i < kPillCount; ++i) create_tooltip(pills[i], L"", (UINT_PTR)i);
        return title && subtitle && overall && instructions && reason && reset && defaultText && notice && feedback && settingsTitle && statusTitle && matchText && kindCountLabel && footer;
    }

    void set_connected(bool value) {
        connected = value;
        for (HWND h : kind) if (h) EnableWindow(h, connected ? TRUE : FALSE);
        if (reset) EnableWindow(reset, connected ? TRUE : FALSE);
        if (!connected) {
            set_text(feedback, L""); resultMessage.clear();
        }
    }

    void update_from(const SwPluginGuiSnapshot* snapshot) {
        if (!snapshot || snapshot->size < sizeof(SwPluginGuiSnapshot) ||
            snapshot->plugin_status_json.size < sizeof(SwText) || snapshot->plugin_config_json.size < sizeof(SwText) ||
            snapshot->plugin_status_json.bytes > SWPLUGIN_GUI_MAX_REPLY_BYTES || snapshot->plugin_config_json.bytes > SWPLUGIN_GUI_MAX_REPLY_BYTES ||
            (snapshot->plugin_status_json.bytes && !snapshot->plugin_status_json.data) ||
            (snapshot->plugin_config_json.bytes && !snapshot->plugin_config_json.data)) return;
        std::string status(snapshot->plugin_status_json.data ? snapshot->plugin_status_json.data : "", snapshot->plugin_status_json.bytes);
        std::string config(snapshot->plugin_config_json.data ? snapshot->plugin_config_json.data : "", snapshot->plugin_config_json.bytes);
        model = evaluate(status, config, snapshot->flags);
        set_text(notice, W(webmap_gui::save_notice((snapshot->flags & SWPLUGIN_GUI_SNAPSHOT_HOOKED) != 0)));
        const char* version = json::find_value(status.c_str(), "version");
        std::string versionText; if (version) json::get_str(status.c_str(), "version", versionText);
        std::wstring titleText = L"連携プラグイン webmap.dll";
        if (!versionText.empty()) titleText += L" " + W(versionText);
        set_text(subtitle, titleText);
        for (unsigned i = 0; i < kGuiKindCount; ++i) {
            set_enabled(kind[i], model.configValid && connected);
            const WPARAM check = model.kinds[i] ? BST_CHECKED : BST_UNCHECKED;
            if ((WPARAM)SendMessageW(kind[i], BM_GETCHECK, 0, 0) != check) {
                SendMessageW(kind[i], BM_SETCHECK, check, 0); redraw_control(kind[i]);
            }
        }
        set_text(overall, W(model.overall));
        if (overallDrawn != (int)model.overallTone + 1) { overallDrawn = (int)model.overallTone + 1; InvalidateRect(overall, nullptr, FALSE); }
        overallTip = W(model.overallTip); update_tooltip(overall, overallTip);
        for (int i = 0; i < 4; ++i) {
            const Stage& st = model.stages[i];
            set_text(stageLabels[i], W(st.name));
            set_text(stageHelp[i], i == 0 ? L"WebMapBridge から車両の位置を受信しているか" :
                i == 1 ? L"WebMap とサーバーの時刻のずれを測定" :
                i == 2 ? L"ゲーム内の位置と照らし合わせて正しさを確認" : L"遠くの車両の位置を補って配信");
            set_text(stageNumbers[i], W(st.numbers));
        }
        std::wstring match = L"照合回数: " + (model.matchOk.empty() ? L"—" : W(model.matchOk)) +
            L"　うち不一致: " + (model.matchBad.empty() ? L"—" : W(model.matchBad));
        set_text(matchText, match);
        // The unmanned-aircraft count shares the kinds line, so the status card keeps its height (no extra row).
        set_text(kindCountLabel, L"種類を取得済みの車両: " + (model.kindVehicles.empty() ? L"—" : W(model.kindVehicles)) + L" 台" +
            (!model.kindsKnown ? std::wstring(L"（種類一覧は未受信）")
             : model.droneKnown ? L"（うち無人機 " + W(model.droneVehicles) + L" 台）"
             : std::wstring(L"（無人機の一覧は未受信）")));
        for (int i = 0; i < kPillCount; ++i) {
            const PillInfo& pi = kPillInfo[i]; const Stage& st = model.stages[pi.stage];
            std::wstring label = W(st.choices[pi.choice]); set_text(pills[i], label);
            bool active = label == W(st.current);
            COLORREF bg = color(active ? st.tone : tone_gray, true);
            COLORREF fg = active ? color(st.tone, false) : RGB(173,181,189);
            (void)bg; (void)fg;
            std::string tip = badge_tooltip(model, (unsigned)pi.stage, (unsigned)pi.choice);
            pillTips[i] = W(tip); update_tooltip(pills[i], pillTips[i]);
            const int drawn = active ? (int)st.tone + 1 : -1;   // owner-drawn: repaint only when its look changes
            if (pillDrawn[i] != drawn) { pillDrawn[i] = drawn; InvalidateRect(pills[i], nullptr, FALSE); }
        }
        set_enabled(reset, connected && model.configValid);
        if (!resultMessage.empty()) { set_text(feedback, resultMessage); resultMessage.clear(); }
        if (!laidOut) { layout_controls(); redraw(); }
        // No layout or full repaint here otherwise: this runs on every poll, and set_text/set_enabled above
        // repaint only the controls that changed (a full repaint every second flickers).
    }

    void layout_controls() {
        if (!window) return;
        laidOut = true;
        RECT rc{}; GetClientRect(window, &rc); clientWidth = rc.right; clientHeight = rc.bottom;
        const int content = s(contentHeight);
        SCROLLINFO si{}; si.cbSize = sizeof si; si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
        si.nMin = 0; si.nMax = content; si.nPage = (UINT)clientHeight;
        if (scrollY > (uint32_t)max(0, content - clientHeight)) scrollY = (uint32_t)max(0, content - clientHeight);
        si.nPos = (int)scrollY; SetScrollInfo(window, SB_VERT, &si, TRUE);
        int w = clientWidth * 96 / (int)(layout.dpi ? layout.dpi : 96);
        int rightW = max(420, w - 386);
        // Header card 8..56, status cards kCardTop..kCardTop+kCardHeight (logical px; paint() uses the same).
        place(title, 18, 10, 300, 25);   // ends above the subtitle (y 35)
        place(subtitle, 18, 35, 430, 20);
        place(overall, max(470, w - 290), 15, 270, 32);
        place(settingsTitle, 28, 76, 318, 28);
        // White setting and status cards are drawn behind their controls.
        place(instructions, 28, 106, 318, 46);
        for (unsigned i = 0; i < kGuiKindCount; ++i) {
            // ミサイル | 無人機 / 船 | 戦車 / 潜水艦 | 航空機 / そのほか. The first row is wider (no 非推奨 badge there).
            int col = (int)(i % 2), row = (int)(i / 2);
            int x = 28 + col * 164, y = 158 + row * 40;
            place(kind[i], x, y, row == 0 ? 132 : 96, 28);
            if (kKindDeprecated[i]) place(deprecated[i], x + 99, y + 2, 53, 22);
        }
        place(reason, 28, 312, 318, 78);
        place(reset, 28, 396, 126, 32); place(defaultText, 166, 398, 180, 28);
        place(notice, 28, 434, 318, 22); place(feedback, 28, 460, 318, 46);
        place(statusTitle, 390, 76, rightW - 24, 28);
        for (int i = 0; i < 4; ++i) {
            int y = kStageTop + i * kStageStep;
            // The help line is a single line: its column starts at 548 so it fits the long first line at 100 % (266 px).
            place(stageLabels[i], 390, y, 130, 23);
            place(stageHelp[i], 528, y, rightW - 162, 23);
            place(stageNumbers[i], 390, y + 52, rightW - 24, 23);
        }
        place(matchText, 390, 422, rightW - 24, 22);
        place(kindCountLabel, 390, 444, rightW - 24, 22);
        place(footer, 390, 470, rightW - 24, 42);
        for (int i = 0; i < kPillCount; ++i) {
            const PillInfo& pi = kPillInfo[i]; int rowY = kStageTop + pi.stage * kStageStep + 27;
            int col = pi.choice;
            int x = 390 + col * 70;
            int width = 64;
            if (pi.stage == 1) { x = 390 + col * 72; width = 66; }
            if (pi.stage == 2) { x = 390 + col * 70; width = 64; }
            if (pi.stage == 3) { x = 390 + col * 72; width = 66; }
            place(pills[i], x, rowY, width, 25);
        }
        // Card geometry is in logical pixels; the paint handler applies the same scale and scroll.
        (void)rightW;
    }

    void paint(HDC dc) {
        RECT client{ 0,0,clientWidth,clientHeight };
        HBRUSH bg = CreateSolidBrush(RGB(248,249,250)); FillRect(dc, &client, bg); DeleteObject(bg);
        int left = s(12), top = s(kCardTop) - (int)scrollY, cardH = s(kCardHeight), leftW = s(350);
        int rightX = s(374), rightW = max(s(420), clientWidth - rightX - s(12));
        HBRUSH white = CreateSolidBrush(RGB(255,255,255)); HPEN border = CreatePen(PS_SOLID, 1, RGB(222,226,230));
        HGDIOBJ oldBrush = SelectObject(dc, white), oldPen = SelectObject(dc, border);
        Rectangle(dc, s(12), s(8) - (int)scrollY, clientWidth - s(12), s(58) - (int)scrollY);
        Rectangle(dc, left, top, left + leftW, top + cardH);
        Rectangle(dc, rightX, top, rightX + rightW, top + cardH);
        SelectObject(dc, oldBrush); SelectObject(dc, oldPen); DeleteObject(white); DeleteObject(border);
    }

    void draw_button(const DRAWITEMSTRUCT* d) {
        int id = (int)d->CtlID;
        Tone tone = tone_gray; bool active = false; std::wstring text;
        if (id == 3) { tone = model.overallTone; active = true; text = W(model.overall); }
        else if (id >= kPillBase && id < kPillBase + kPillCount) {
            int index = id - kPillBase; const PillInfo& pi = kPillInfo[index]; const Stage& st = model.stages[pi.stage];
            text = W(st.choices[pi.choice]); active = text == W(st.current); tone = active ? st.tone : tone_gray;
        } else return;
        COLORREF bg = active ? color(tone, true) : RGB(248,249,250);
        COLORREF fg = active ? color(tone, false) : RGB(173,181,189);
        HBRUSH brush = CreateSolidBrush(bg); FillRect(d->hDC, &d->rcItem, brush); DeleteObject(brush);
        HPEN pen = CreatePen(PS_SOLID, 1, active ? color(tone, false) : RGB(233,236,239));
        HGDIOBJ oldPen = SelectObject(d->hDC, pen), oldBrush = SelectObject(d->hDC, GetStockObject(NULL_BRUSH));
        Rectangle(d->hDC, d->rcItem.left, d->rcItem.top, d->rcItem.right, d->rcItem.bottom);
        SelectObject(d->hDC, oldBrush); SelectObject(d->hDC, oldPen); DeleteObject(pen);
        SetBkMode(d->hDC, TRANSPARENT); SetTextColor(d->hDC, fg);
        HFONT oldFont = (HFONT)SelectObject(d->hDC, layout.font);
        RECT r = d->rcItem; InflateRect(&r, -s(3), -s(1));
        DrawTextW(d->hDC, text.c_str(), (int)text.size(), &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(d->hDC, oldFont);
        if (d->itemState & ODS_FOCUS) DrawFocusRect(d->hDC, &d->rcItem);
    }

    void show_message(const MutationFeedback& m) {
        feedbackColor = m.pending ? RGB(133,100,4) : m.success ? RGB(21,87,36) : m.unknown ? RGB(133,100,4) : RGB(114,28,36);
        resultMessage = W(m.message); set_text(feedback, resultMessage); InvalidateRect(feedback, nullptr, TRUE);
    }

    // 既定に戻す asks first (host.confirm). いいえ sends nothing and changes nothing. A host without the question sends at once.
    bool confirm_reset() {
        if (!connected || !host.call_ipc) return false;   // no question for a reset that cannot be sent
        if (!host_has_confirm(host)) return true;
        static const char message[] = u8"すべての設定を既定の値に戻します。よろしいですか？";
        const SwText text{ sizeof(SwText), (uint32_t)(sizeof message - 1), message };
        uint32_t accepted = 0;
        const SwResult rc = host.confirm(host.gui_context, &text, &accepted);
        return rc == SWPLUGIN_OK && accepted == 1;
    }

    void mutate(unsigned index, bool value, bool defaults) {
        if (!connected || !host.call_ipc) return;
        std::string request = defaults ? defaults_request() : set_request(index, value);
        if (request.empty()) return;
        std::vector<char> reply(SWPLUGIN_GUI_MAX_REPLY_BYTES); uint32_t replyBytes = 0;
        SwText req{ sizeof(SwText), (uint32_t)request.size(), request.data() };
        SwResult rc = host.call_ipc(host.gui_context, &req, reply.data(), (uint32_t)reply.size(), &replyBytes);
        bool transport = rc == SWPLUGIN_GUI_E_TRANSPORT || rc == SWPLUGIN_GUI_E_DISCONNECTED;
        std::string response(reply.data(), replyBytes);
        MutationFeedback outcome = mutation_feedback(response, transport || rc != SWPLUGIN_OK);
        show_message(outcome);
        if (outcome.success) {
            const char* cfg = json::find_value(response.c_str(), "config");
            if (defaults && cfg) {
                for (unsigned i = 0; i < kGuiKindCount; ++i) {
                    bool v = false; if (json::get_bool(cfg, (std::string("webmap.") + kKindKeys[i]).c_str(), v)) {
                        model.kinds[i] = v; SendMessageW(kind[i], BM_SETCHECK, v ? BST_CHECKED : BST_UNCHECKED, 0);
                    }
                }
            } else if (!defaults && index < kGuiKindCount) {
                model.kinds[index] = value; SendMessageW(kind[index], BM_SETCHECK, value ? BST_CHECKED : BST_UNCHECKED, 0);
            }
            if (host.request_refresh) host.request_refresh(host.gui_context);
        } else if (transport) {
            // The server may have committed the setting. A subsequent snapshot is authoritative.
            if (host.request_refresh) host.request_refresh(host.gui_context);
        } else {
            // Revert to the values from the last confirmed snapshot.
            for (unsigned i = 0; i < kGuiKindCount; ++i) SendMessageW(kind[i], BM_SETCHECK, model.kinds[i] ? BST_CHECKED : BST_UNCHECKED, 0);
        }
        // Only the result line and the checkboxes can have changed: repaint those, not the whole page (a full
        // RedrawWindow here made the screen flash on every click). The next snapshot repaints what it changes.
        redraw_control(feedback);
        for (unsigned i = 0; i < kGuiKindCount; ++i) redraw_control(kind[i]);
    }

    void command(int id, int code) {
        if (updating || code != BN_CLICKED) return;
        if (id >= kKindBase && id < kKindBase + (int)kGuiKindCount) {
            unsigned index = (unsigned)(id - kKindBase);
            bool value = SendMessageW(kind[index], BM_GETCHECK, 0, 0) == BST_CHECKED;
            mutate(index, value, false);
        } else if (id == kResetId) {
            // Asked first; mutate() checks connected again, since the question may have been answered after a disconnect.
            if (confirm_reset()) mutate(0, false, true);
        }
    }

    void scroll(int command, int thumb) {
        int old = (int)scrollY, next = old;
        switch (command) {
        case SB_LINEUP: next -= s(24); break; case SB_LINEDOWN: next += s(24); break;
        case SB_PAGEUP: next -= clientHeight; break; case SB_PAGEDOWN: next += clientHeight; break;
        case SB_THUMBPOSITION: case SB_THUMBTRACK: next = thumb; break;
        case SB_TOP: next = 0; break; case SB_BOTTOM: next = s(contentHeight); break;
        default: return;
        }
        int maxScroll = max(0, s(contentHeight) - clientHeight); next = max(0, min(maxScroll, next));
        if (next == old) return; scrollY = (uint32_t)next; layout_controls(); redraw();
    }
};

LRESULT CALLBACK panel_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    try {
    View* self = reinterpret_cast<View*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp); self = static_cast<View*>(cs->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)self); self->window = h;
    }
    if (!self) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_CREATE: return self->create_controls() ? 0 : -1;
    case WM_SIZE: self->layout_controls(); self->redraw(); return 0;
    case WM_ERASEBKGND: return 1;   // paint() fills the whole client area
    case WM_VSCROLL: { SCROLLINFO si{}; si.cbSize = sizeof si; si.fMask = SIF_TRACKPOS; GetScrollInfo(h, SB_VERT, &si); self->scroll(LOWORD(wp), si.nTrackPos); return 0; }
    case WM_MOUSEWHEEL: self->scroll(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? SB_LINEUP : SB_LINEDOWN, 0); return 0;
    case WM_COMMAND: self->command(LOWORD(wp), HIWORD(wp)); return 0;
    case WM_DRAWITEM: self->draw_button(reinterpret_cast<DRAWITEMSTRUCT*>(lp)); return TRUE;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp; HWND control = (HWND)lp;
        if (control == self->reason || control == self->notice) SetTextColor(dc, control == self->reason ? RGB(133,100,4) : RGB(108,117,125));
        else if (control == self->feedback) SetTextColor(dc, self->feedbackColor);
        else SetTextColor(dc, RGB(73,80,87));
        SetBkMode(dc, TRANSPARENT); return (LRESULT)GetStockObject(NULL_BRUSH);
    }
    case WM_PAINT: { PAINTSTRUCT ps{}; HDC dc = BeginPaint(h, &ps); self->paint(dc); EndPaint(h, &ps); return 0; }
    case WM_DESTROY:
        if (self->tooltip) { DestroyWindow(self->tooltip); self->tooltip = nullptr; }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
    } catch (...) {
        OutputDebugStringW(L"WebMap GUI window callback raised an exception.\n");
        return msg == WM_CREATE ? -1 : DefWindowProcW(h, msg, wp, lp);
    }
}

SwResult SWPLUGIN_CALL create(const SwPluginGuiCreate* input, SwPluginGuiView* output) {
    if (!input || input->size < sizeof(SwPluginGuiCreate) || !input->parent || !input->host ||
        input->host->size < offsetof(SwPluginGuiHost, confirm) || !output || output->size < sizeof(SwPluginGuiView)) return SWPLUGIN_E_INVALID;
    if (!g_classRegistered) {
        WNDCLASSEXW cls{}; cls.cbSize = sizeof cls; cls.lpfnWndProc = panel_proc;
        cls.hInstance = input->module; cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        cls.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); cls.lpszClassName = kClassName;
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return SWPLUGIN_E_INTERNAL;
        g_classRegistered = true;
    }
    View* view = new (std::nothrow) View(); if (!view) return SWPLUGIN_E_INTERNAL;
    view->module = input->module; view->layout = input->layout;
    // Copies only what the host has (an older host is shorter than this header's struct); the rest stays zero.
    std::memcpy(&view->host, input->host, (std::min)(static_cast<size_t>(input->host->size), sizeof view->host));
    view->window = CreateWindowExW(WS_EX_CONTROLPARENT, kClassName, L"", WS_CHILD | WS_VSCROLL,   // no WS_CLIPCHILDREN: see redraw()
        0, 0, input->layout.width_px, input->layout.height_px, input->parent, nullptr, input->module, view);
    if (!view->window) {
        delete view;
        if (!g_liveViews && g_classRegistered) { UnregisterClassW(kClassName, input->module); g_classRegistered = false; }
        return SWPLUGIN_E_INTERNAL;
    }
    InterlockedIncrement(&g_liveViews);
    output->child = view->window; output->view_context = view; return SWPLUGIN_OK;
}
void SWPLUGIN_CALL layout(void* context, const SwPluginGuiLayout* value) {
    if (!context || !value || value->size < sizeof(SwPluginGuiLayout)) return;
    View& view = *static_cast<View*>(context); view.layout = *value;
    view.set_font(view.window, value->font);
    for (unsigned i = 0; i < kGuiKindCount; ++i) view.set_font(view.kind[i], value->font);
    for (HWND h : view.deprecated) view.set_font(h, value->font);
    // The tooltip wrap width is in device pixels of the current DPI: set it again on every DPI change.
    if (view.tooltip) SendMessageW(view.tooltip, TTM_SETMAXTIPWIDTH, 0, view.s(420));
    view.set_font(view.reset, value->font); view.set_font(view.defaultText, value->font);
    view.set_font(view.instructions, value->font); view.set_font(view.reason, value->font); view.set_font(view.notice, value->font);
    view.set_font(view.feedback, value->font); view.set_font(view.subtitle, value->font); view.set_font(view.stageHelp[0], value->font);
    for (int i = 0; i < 4; ++i) { view.set_font(view.stageLabels[i], value->font); view.set_font(view.stageHelp[i], value->font); view.set_font(view.stageNumbers[i], value->font); }
    view.set_font(view.title, value->heading_font); view.set_font(view.statusTitle, value->heading_font);
    view.set_font(view.settingsTitle, value->heading_font);
    view.set_font(view.overall, value->font); view.set_font(view.matchText, value->font); view.set_font(view.kindCountLabel, value->font);
    for (HWND h : view.pills) view.set_font(h, value->font);
    view.layout_controls(); view.redraw();
}
void SWPLUGIN_CALL update(void* context, const SwPluginGuiSnapshot* snapshot) {
    if (context) static_cast<View*>(context)->update_from(snapshot);
}
void SWPLUGIN_CALL set_visible(void* context, uint32_t visible) {
    if (!context) return; View& view = *static_cast<View*>(context);
    if (view.window) ShowWindow(view.window, visible ? SW_SHOW : SW_HIDE);
}
void SWPLUGIN_CALL set_connected(void* context, uint32_t connected) {
    if (context) static_cast<View*>(context)->set_connected(connected != 0);
}
void SWPLUGIN_CALL destroy(void* context) {
    if (!context) return; View* view = static_cast<View*>(context);
    if (view->window) DestroyWindow(view->window);
    if (InterlockedDecrement(&g_liveViews) == 0 && g_classRegistered) {
        UnregisterClassW(kClassName, view->module); g_classRegistered = false;
    }
    delete view;
}

} // namespace

SwResult init(SwPluginGuiApi* out) {
    if (!out || out->size < sizeof(SwPluginGuiApi)) return SWPLUGIN_E_INVALID;
    SwPluginGuiApi api{}; api.size = sizeof api; api.required_major = SWPLUGIN_GUI_ABI_MAJOR;
    api.required_minor = SWPLUGIN_GUI_ABI_MINOR;
    static const char id[] = "webmap";
    api.plugin_id = SwText{ sizeof(SwText), (uint32_t)(sizeof(id) - 1), id };
    api.plugin_version = SwVersion{ sizeof(SwVersion), WEBMAP_VERSION_MAJOR, WEBMAP_VERSION_MINOR, WEBMAP_VERSION_PATCH };
    api.create = create; api.layout = layout; api.update = update; api.set_visible = set_visible;
    api.set_connected = set_connected; api.destroy = destroy;
    *out = api; return SWPLUGIN_OK;
}

} // namespace webmap_gui
