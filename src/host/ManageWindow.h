#pragma once

#include <windows.h>

// Opens the Manage Windows window, or brings it forward if it's already open.
// The owner is told (via kHiddenStateChangedMessageName) when it changes the
// state of any window, and gets kWindowRefusedMessage when Windows won't let it.
constexpr UINT kWindowRefusedMessage = WM_APP + 4;
void ShowManageWindow(HINSTANCE instance, HWND owner);
