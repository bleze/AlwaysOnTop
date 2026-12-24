#pragma once

#include <windows.h>

#include <string>
#include <vector>

[[nodiscard]] bool IsPinned(HWND hwnd);
[[nodiscard]] bool IsHidden(HWND hwnd);
[[nodiscard]] bool IsHiddenInTray(HWND hwnd);

// Every pinned and/or hidden window, topmost first.
[[nodiscard]] std::vector<HWND> CollectManagedWindows();

[[nodiscard]] std::wstring GetWindowProcessPath(HWND hwnd);

// The executable's FileDescription (e.g. "Brave Browser"), falling back to its
// file name without extension.
[[nodiscard]] std::wstring GetProcessDisplayName(const std::wstring& processPath);

void UnpinWindow(HWND hwnd);
void UnhideWindow(HWND hwnd);

// Moves a pinned window past other pinned windows in the real z-order: up for
// negative steps, down for positive ones. Returns false if Windows refused.
bool MovePinnedWindow(HWND hwnd, int steps);
