#pragma once

#include <windows.h>

#include <string>

// Strips a leading "v"/"V" from a release tag ("v0.4.7" -> "0.4.7"), matching
// the bare PROJECT_VERSION string used to name per-version build outputs.
[[nodiscard]] inline std::wstring StripVersionTagPrefix(std::wstring text)
{
    if (!text.empty() && (text[0] == L'v' || text[0] == L'V')) {
        text.erase(0, 1);
    }
    return text;
}

// Task Manager has its own persisted "Always on top" setting that it can't be
// told about, so toggling its topmost state ourselves would just leave the
// two out of sync. We leave its pinning to that setting instead.
[[nodiscard]] inline bool IsTaskManagerWindow(HWND hwnd)
{
    wchar_t className[32] = {};
    return GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) != 0 &&
        wcscmp(className, L"TaskManagerWindow") == 0;
}

// Files for 32-bit apps, each followed by the version and its extension.
constexpr const wchar_t* kHookDll32Prefix = L"AlwaysOnTopHook32-";
constexpr const wchar_t* kHelper32Prefix = L"AlwaysOnTopHelper32-";

// Custom system-menu command ids. Must stay below 0xF000 (that range is reserved
// for Windows' own SC_* system commands) and keep their low 4 bits zero, since
// WM_SYSCOMMAND handling masks wParam with 0xFFF0 before comparing.
constexpr UINT kAlwaysOnTopCommandId = 0x1000;
constexpr UINT kHideWindowCommandId = 0x1010;
constexpr UINT kHideInTrayCommandId = 0x1020;
constexpr UINT kManageWindowsCommandId = 0x1030;

// Window property marking that we hid this window; only our own dialog unhides it.
constexpr const wchar_t* kHiddenProp = L"AlwaysOnTop.Hidden";

// Set alongside kHiddenProp when the window was hidden via Hide in Tray, so the
// host gives it its own tray icon.
constexpr const wchar_t* kHiddenInTrayProp = L"AlwaysOnTop.HiddenInTray";

// Set as well when the boss key hid the window, so that it can bring it back.
constexpr const wchar_t* kBossHiddenProp = L"AlwaysOnTop.BossHidden";

// Set on windows that were pinned through us, rather than by their own app.
constexpr const wchar_t* kPinnedProp = L"AlwaysOnTop.Pinned";

// Set once a window has been pinned for belonging to an always pinned app.
constexpr const wchar_t* kAutoPinnedProp = L"AlwaysOnTop.AutoPinned";

// Set on windows we made see-through (see SetOpacity).
constexpr const wchar_t* kOpacityProp = L"AlwaysOnTop.Opacity";

// Host tray window class; the hook DLL looks it up to notify the host.
constexpr const wchar_t* kHostWindowClassName = L"AlwaysOnTopHostWindow";

// Registered message the hook DLL posts to the host window whenever it hides,
// pins or unpins a window, so the host can add a tray icon or an outline for it
// without polling.
constexpr const wchar_t* kHiddenStateChangedMessageName = L"AlwaysOnTop.HiddenStateChanged";

// Registered message the hook DLL posts to the host window when Manage Windows
// is chosen from a system menu.
constexpr const wchar_t* kShowManageWindowMessageName = L"AlwaysOnTop.ShowManageWindow";

// Export names used by the host executable.
constexpr const char* kStartHooksExport = "Aot_Start";
constexpr const char* kStopHooksExport = "Aot_Stop";
// Unhooks without touching any window state (no restoring hidden windows or
// stripping menu items). Used to release the DLL for an in-place self-update,
// where the same window state should carry over to the relaunched process.
constexpr const char* kUnhookOnlyExport = "Aot_Unhook";