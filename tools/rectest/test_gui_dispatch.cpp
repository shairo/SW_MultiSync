// The GUI message loop step (src/gui/ui_dispatch.h) must mark a click on a child control as user
// input while the control's BN_CLICKED reaches the parent, also when IsDialogMessageW handles it.
// usage: test_gui_dispatch   prints RESULT: ok / RESULT: FAIL
#include "../../src/gui/ui_dispatch.h"
#include "test_desktop.h"
#include <cstdio>

static bool g_flag = false;
static int g_clicked = 0, g_clickedAsInput = 0;

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_COMMAND && HIWORD(w) == BN_CLICKED) { ++g_clicked; if (g_flag) ++g_clickedAsInput; return 0; }
    return DefWindowProcW(h, m, w, l);
}

static void pump(HWND top) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) ui_dispatch::dispatch(top, msg, g_flag);
}

int main() {
    // Before any window is created: the windows of this test go on a private desktop (test_desktop.h).
    const bool onPrivateDesktop = enter_private_desktop(L"gui_dispatch_test") != nullptr;
    if (!onPrivateDesktop) std::printf("private desktop: FAIL\n");
    WNDCLASSW wc{}; wc.lpfnWndProc = Proc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"TestGuiDispatch";
    RegisterClassW(&wc);
    HWND top = CreateWindowExW(0, wc.lpszClassName, L"t", WS_OVERLAPPEDWINDOW, 0, 0, 300, 200, nullptr, nullptr, wc.hInstance, nullptr);
    HWND box = CreateWindowExW(0, L"BUTTON", L"box", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                               10, 10, 120, 24, top, (HMENU)(INT_PTR)4101, wc.hInstance, nullptr);
    pump(top);
    // a mouse click on the child, queued like real input (IsDialogMessageW sees it first)
    PostMessageW(box, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    PostMessageW(box, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
    pump(top);
    // a key press on the focused child (space toggles a checkbox)
    SetFocus(box);
    PostMessageW(box, WM_KEYDOWN, VK_SPACE, 0x00390001);
    PostMessageW(box, WM_KEYUP, VK_SPACE, 0xC0390001);
    pump(top);
    // a non-input message must not be marked as input
    bool timerAsInput = ui_dispatch::is_user_input(WM_TIMER);
    printf("clicks %d, as user input %d, timer as input %d\n", g_clicked, g_clickedAsInput, timerAsInput ? 1 : 0);
    const bool ok = onPrivateDesktop && g_clicked == 2 && g_clickedAsInput == 2 && !timerAsInput && !g_flag;
    DestroyWindow(top);
    printf("RESULT: %s\n", ok ? "ok" : "FAIL");
    return ok ? 0 : 1;
}
