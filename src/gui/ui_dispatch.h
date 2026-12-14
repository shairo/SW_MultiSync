// One step of the GUI message loop. Kept apart from gui.cpp so tools/rectest/test_gui_dispatch.cpp can
// drive the same code. `inputFlag` is true only while a user input message (keyboard, mouse,
// WM_COMMAND, WM_NOTIFY) is being handled: plug-in screens may call the IPC only then
// (plugin_gui_host.h do_call). IsDialogMessageW dispatches mouse and keyboard messages for the
// window's children itself, so the flag must already be set when it is called.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace ui_dispatch {

inline bool is_user_input(UINT message) {
    return (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
        (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) || message == WM_COMMAND || message == WM_NOTIFY;
}

inline void dispatch(HWND dialog, MSG& msg, bool& inputFlag) {
    inputFlag = is_user_input(msg.message);
    if (!IsDialogMessageW(dialog, &msg)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    inputFlag = false;
}

} // namespace ui_dispatch
