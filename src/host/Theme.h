#pragma once

#include <windows.h>

constexpr COLORREF kDarkBackground = RGB(32, 32, 32);
constexpr COLORREF kDarkText = RGB(240, 240, 240);

// The real one, regardless of compatibility settings. 0 if unknown.
[[nodiscard]] DWORD GetWindowsBuild();

[[nodiscard]] bool IsHighContrastEnabled();

// The system's app theme setting. Always false in high contrast, which brings
// its own colors that ours must not override.
[[nodiscard]] bool IsSystemDarkModeEnabled();

void ApplyDarkTitleBar(HWND hwnd, bool dark);

// Lets this process's menus and controls follow the system light/dark setting.
void AllowSystemTheme();

// Menus cache their theme, so drop it when the system setting changes.
void RefreshMenuTheme();

[[nodiscard]] bool IsThemeChange(UINT message, LPARAM lParam);
