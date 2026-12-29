#pragma once

#include <windows.h>

#include <string>
#include <vector>

[[nodiscard]] bool IsPinned(HWND hwnd);
[[nodiscard]] bool IsHidden(HWND hwnd);
[[nodiscard]] bool IsHiddenInTray(HWND hwnd);

// A regular window of some app: visible, with a title, and neither a dialog nor
// a tool window. Excludes our own windows and Task Manager.
[[nodiscard]] bool IsOpenWindow(HWND hwnd);

// Every pinned and/or hidden window, topmost first.
[[nodiscard]] std::vector<HWND> CollectManagedWindows();

// Every other window for which IsOpenWindow is true, topmost first.
[[nodiscard]] std::vector<HWND> CollectOpenWindows();

[[nodiscard]] std::wstring GetWindowProcessPath(HWND hwnd);

// The executable's FileDescription (e.g. "Brave Browser"), falling back to its
// file name without extension.
[[nodiscard]] std::wstring GetProcessDisplayName(const std::wstring& processPath);

// A Store app's id if the window belongs to one. Those all live in a window of
// ApplicationFrameHost.exe, so its process says nothing.
[[nodiscard]] std::wstring GetStoreAppId(HWND hwnd);

// Identifies an app in the settings: its file name, as its path can change with
// every update, or its id for Store apps. Empty if unknown.
[[nodiscard]] std::wstring GetWindowAppKey(HWND hwnd);

// These return false if Windows refused, which it does for windows of elevated
// apps unless we're elevated too, or if the app hangs.
bool PinWindow(HWND hwnd);
bool UnpinWindow(HWND hwnd);
enum class HideKind { Tray, BossKey };
bool HideManagedWindow(HWND hwnd, HideKind kind);
// In percent. Unpinning resets it to 100.
bool SetOpacity(HWND hwnd, int percent);
[[nodiscard]] int GetOpacity(HWND hwnd);

void UnhideWindow(HWND hwnd);

// Moves a pinned window past other pinned windows in the real z-order: up for
// negative steps, down for positive ones. Returns false if Windows refused.
bool MovePinnedWindow(HWND hwnd, int steps);
