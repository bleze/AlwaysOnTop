#pragma once

#include <windows.h>

// Opens the Settings window, or brings it forward if it's already open. The
// owner is the window that gets the hotkeys (see RegisterHotkeys), and is told
// (via kHiddenStateChangedMessageName) when pinned windows should look different.
void ShowSettingsWindow(HINSTANCE instance, HWND owner);
