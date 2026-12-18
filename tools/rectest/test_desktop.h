// Runs a GUI test's windows on a desktop of their own. On the user's desktop another app can take the foreground
// (WM_ACTIVATE 0 drops the focus from an edit), and the user's keys reach a test window while it is in front, so a
// result depended on what the user did during the run. A private desktop receives no keys or activation from the
// user's desktop, and the GUI code is the same on it.
#pragma once
#include <windows.h>
#include <cstdio>

// Creates the desktop "<name>_<process id>" and switches the calling thread to it. The name differs per test and per
// run, so two runs at once do not share one desktop. Call it before the test creates any window: SetThreadDesktop
// fails once the thread has windows. Returns nullptr after printing the reason. The handle stays open until the
// process exits, so the windows stay valid.
inline HDESK enter_private_desktop(const wchar_t* name) {
    wchar_t full[128];
    swprintf_s(full, sizeof full / sizeof full[0], L"%ls_%lu", name, GetCurrentProcessId());
    HDESK desk = CreateDesktopW(full, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desk) { std::printf("CreateDesktop: %lu\n", GetLastError()); return nullptr; }
    if (!SetThreadDesktop(desk)) { std::printf("SetThreadDesktop: %lu\n", GetLastError()); CloseDesktop(desk); return nullptr; }
    return desk;
}
