#include "Theme.h"

#include <dwmapi.h>

#include <initializer_list>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace {

// Windows has no documented way to give Win32 popup menus the dark theme. These
// uxtheme exports (by ordinal only) are what Explorer uses, and exist from
// Windows 10 1809. Without them the menus simply stay light.
[[nodiscard]] FARPROC GetThemeExport(WORD ordinal)
{
    static const HMODULE module = []() -> HMODULE {
        if (GetWindowsBuild() < 17763) {
            return nullptr;
        }
        return LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }();
    return module != nullptr ? GetProcAddress(module, MAKEINTRESOURCEA(ordinal)) : nullptr;
}

} // namespace

DWORD GetWindowsBuild()
{
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto getVersion =
        reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW version = {};
    version.dwOSVersionInfoSize = sizeof(version);
    return getVersion != nullptr && getVersion(&version) == 0 ? version.dwBuildNumber : 0;
}

bool IsHighContrastEnabled()
{
    HIGHCONTRASTW highContrast = {};
    highContrast.cbSize = sizeof(highContrast);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(highContrast), &highContrast, 0) &&
        (highContrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

bool IsSystemDarkModeEnabled()
{
    if (IsHighContrastEnabled()) {
        return false;
    }

    DWORD value = 1;
    DWORD size = sizeof(value);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &size);
    return status == ERROR_SUCCESS && value == 0;
}

void ApplyDarkTitleBar(HWND hwnd, bool dark)
{
    const BOOL enabled = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &enabled, sizeof(enabled));
}

void AllowSystemTheme()
{
    constexpr WORD kSetPreferredAppMode = 135;
    constexpr int kAllowDark = 1;
    if (const auto setMode = reinterpret_cast<int(WINAPI*)(int)>(GetThemeExport(kSetPreferredAppMode))) {
        setMode(kAllowDark);
    }
}

void RefreshMenuTheme()
{
    constexpr WORD kRefreshImmersiveColorPolicyState = 104;
    constexpr WORD kFlushMenuThemes = 136;
    for (const WORD ordinal : {kRefreshImmersiveColorPolicyState, kFlushMenuThemes}) {
        if (const auto refresh = reinterpret_cast<void(WINAPI*)()>(GetThemeExport(ordinal))) {
            refresh();
        }
    }
}

bool IsThemeChange(UINT message, LPARAM lParam)
{
    return message == WM_SETTINGCHANGE && lParam != 0 &&
        wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0;
}
