#pragma once

#include <windows.h>

#include <string>
#include <vector>

enum HotkeyAction { kHotkeyPin, kHotkeyHide, kHotkeyManage, kHotkeyBoss, kHotkeyCount };

struct Settings {
    // MOD_* flags in the high word and the virtual key in the low one, or 0 if
    // turned off.
    DWORD hotkeys[kHotkeyCount] = {
        MAKELONG('T', MOD_CONTROL | MOD_WIN),
        MAKELONG('H', MOD_CONTROL | MOD_WIN),
        MAKELONG('W', MOD_CONTROL | MOD_WIN),
        MAKELONG('Z', MOD_CONTROL | MOD_WIN)};
    bool outlinePinned = true;
    // Apps by GetWindowAppKey.
    std::vector<std::wstring> autoPinApps;
    std::vector<std::wstring> bossApps;
};

// Loaded from the registry on first use. Only for the main thread.
[[nodiscard]] Settings& GetSettings();
void SaveSettings();

[[nodiscard]] bool ContainsApp(const std::vector<std::wstring>& apps, const std::wstring& app);
void ToggleApp(std::vector<std::wstring>& apps, const std::wstring& app);
