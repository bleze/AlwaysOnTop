#pragma once

#include <windows.h>

// Opens the Manage Windows window, or brings it forward if it's already open.
// The owner is told (via kHiddenStateChangedMessageName) when a window is
// unhidden from it.
void ShowManageWindow(HINSTANCE instance, HWND owner);
