#pragma once

#include "Settings.h"

#include <windows.h>

#include <string>

// Registers the hotkeys from the settings, in place of any registered before.
// The window gets WM_HOTKEY with a HotkeyAction as the id.
void RegisterHotkeys(HWND hwnd);
void UnregisterHotkeys(HWND hwnd);

// Whether Windows refused a hotkey, which means that another app has it.
[[nodiscard]] bool IsHotkeyTaken(HotkeyAction action);

// Such as "Ctrl+Win+T", or empty if turned off.
[[nodiscard]] std::wstring FormatHotkey(DWORD hotkey);
