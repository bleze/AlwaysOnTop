#include "AlwaysOnTop/GlyphBitmap.h"
#include "AlwaysOnTop/Shared.h"
#include "AlwaysOnTop/Version.h"

#include "DonateWindow.h"
#include "Helper32.h"
#include "Hotkeys.h"
#include "ManageWindow.h"
#include "ManagedWindows.h"
#include "Settings.h"
#include "SettingsWindow.h"
#include "Theme.h"
#include "Updater.h"
#include "WindowRules.h"
#include "resource.h"

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr UINT kTrayCallbackMessage = WM_APP + 1;
constexpr UINT kAboutMenuId = 1000;
constexpr UINT kQuitMenuId = 1001;
constexpr UINT kManageMenuId = 1002;
constexpr UINT kCheckUpdatesMenuId = 1003;
constexpr UINT kRestoreHiddenMenuId = 1005;
constexpr UINT kRestartElevatedMenuId = 1006;
constexpr UINT kDonateMenuId = 1007;
constexpr UINT kSettingsMenuId = 1008;
constexpr UINT kMainTrayIconId = 1;
// Per-hidden-window tray icons get ids from here up, so they never collide
// with the main icon.
constexpr UINT kFirstHiddenTrayIconId = 100;
constexpr const wchar_t* kWindowClassName = kHostWindowClassName;
constexpr wchar_t kMutexName[] = L"Global\\AlwaysOnTop_SingleInstance";
// Named per-version (see the matching comment on the CMake target) so a
// self-update never has to rename or delete a copy some other process still
// has mapped; it just adds a new file and this build only ever looks for its
// own.
constexpr wchar_t kHookDllName[] = L"AlwaysOnTopHook-" AOT_VERSION_STRING_W L".dll";
constexpr wchar_t kHookDllPrefix[] = L"AlwaysOnTopHook";
// Code points shared by Segoe Fluent Icons (Windows 11) and Segoe MDL2 Assets
// (Windows 10).
constexpr wchar_t kManageGlyph = 0xE7C4;
constexpr wchar_t kElevateGlyph = 0xEA18;
constexpr wchar_t kUpdateGlyph = 0xE895;
constexpr wchar_t kAboutGlyph = 0xE946;
constexpr wchar_t kSettingsGlyph = 0xE713;
constexpr wchar_t kDonateGlyph = 0xEB51;
constexpr wchar_t kQuitGlyph = 0xE711;
constexpr wchar_t kRestoreGlyph = 0xE923;
// Posted to the About dialog so it reapplies its title font after the dialog
// manager has finished its own DPI rescaling.
constexpr UINT kUpdateTitleFontMessage = WM_APP + 2;
// Posted to the host window on the first start after a self-update. wParam is
// nonzero if the user asked for the update.
constexpr UINT kUpdatedMessage = WM_APP + 3;
// Passed to the new version when the user asked for the update.
constexpr wchar_t kUpdatedManuallyArgument[] = L"--updated-manually";
constexpr wchar_t kAboutMenuText[] = L"&About AlwaysOnTop...";
constexpr wchar_t kManageMenuText[] = L"&Manage Windows...";
constexpr wchar_t kCheckUpdatesMenuText[] = L"Check for &Updates";
constexpr wchar_t kRestartElevatedMenuText[] = L"Restart as &Administrator";
constexpr wchar_t kSettingsMenuText[] = L"&Settings...";
constexpr wchar_t kDonateMenuText[] = L"&Donate...";
constexpr wchar_t kQuitMenuText[] = L"&Quit";
constexpr UINT_PTR kUpdateCheckTimerId = 1;
constexpr UINT kUpdateCheckIntervalMs = 24 * 60 * 60 * 1000;
// Catches hidden windows that were destroyed or shown again by their own app,
// neither of which notifies us. The same goes for pinned ones.
constexpr UINT_PTR kHiddenTraySyncTimerId = 2;
constexpr UINT kHiddenTraySyncIntervalMs = 2000;

using StartHooksFn = bool (*)();
using StopHooksFn = void (*)();
using UnhookOnlyFn = void (*)();

HINSTANCE g_instance = nullptr;
HWND g_hostWindow = nullptr;
NOTIFYICONDATAW g_trayIcon = {};
HICON g_appIcon = nullptr;
bool g_elevated = false;
HMODULE g_hookModule = nullptr;
StartHooksFn g_startHooks = nullptr;
StopHooksFn g_stopHooks = nullptr;
UnhookOnlyFn g_unhookOnly = nullptr;
HBRUSH g_darkDialogBrush = nullptr;
HFONT g_aboutTitleFont = nullptr;
UINT g_hiddenStateChangedMessage = 0;
UINT g_showManageWindowMessage = 0;
bool g_handedOver = false; // To a new instance, which takes care of all windows.
UINT g_taskbarCreatedMessage = 0;

struct HiddenTrayIcon {
    HWND window;
    UINT id;
    HICON icon;
};

std::vector<HiddenTrayIcon> g_hiddenTrayIcons;
UINT g_nextHiddenTrayIconId = kFirstHiddenTrayIconId;

INT_PTR CALLBACK AboutDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);

[[nodiscard]] bool IsDialogDark(HWND dialog)
{
    return GetWindowLongPtrW(dialog, GWLP_USERDATA) != 0;
}

BOOL CALLBACK ApplyControlThemeProc(HWND control, LPARAM dark)
{
    wchar_t className[32] = {};
    GetClassNameW(control, className, static_cast<int>(std::size(className)));
    if (_wcsicmp(className, WC_BUTTONW) == 0) {
        SetWindowTheme(control, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    }
    return TRUE;
}

void ApplyDialogTheme(HWND dialog)
{
    const bool dark = IsSystemDarkModeEnabled();
    SetWindowLongPtrW(dialog, GWLP_USERDATA, dark ? 1 : 0);
    ApplyDarkTitleBar(dialog, dark);
    EnumChildWindows(dialog, ApplyControlThemeProc, dark ? 1 : 0);
    RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

INT_PTR HandleDialogColor(HWND dialog, HDC hdc)
{
    if (!IsDialogDark(dialog)) {
        return FALSE;
    }

    if (g_darkDialogBrush == nullptr) {
        g_darkDialogBrush = CreateSolidBrush(kDarkBackground);
    }

    SetTextColor(hdc, kDarkText);
    SetBkColor(hdc, kDarkBackground);
    return reinterpret_cast<INT_PTR>(g_darkDialogBrush);
}

[[nodiscard]] std::wstring GetExecutableDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) {
        return {};
    }

    path.resize(length);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }

    return path.substr(0, slash);
}

[[nodiscard]] bool LoadHookModule()
{
    const std::wstring directory = GetExecutableDirectory();
    if (directory.empty()) {
        return false;
    }

    const std::wstring dllPath = directory + L"\\" + kHookDllName;
    g_hookModule = LoadLibraryW(dllPath.c_str());
    if (g_hookModule == nullptr) {
        return false;
    }

    g_startHooks = reinterpret_cast<StartHooksFn>(
        GetProcAddress(g_hookModule, kStartHooksExport));
    g_stopHooks = reinterpret_cast<StopHooksFn>(
        GetProcAddress(g_hookModule, kStopHooksExport));
    g_unhookOnly = reinterpret_cast<UnhookOnlyFn>(
        GetProcAddress(g_hookModule, kUnhookOnlyExport));

    return g_startHooks != nullptr && g_stopHooks != nullptr;
}

void StartHelper32OrLog()
{
    if (!StartHelper32(GetExecutableDirectory())) {
        OutputDebugStringW(L"AlwaysOnTop: 32-bit helper unavailable, 32-bit apps won't get our menu items\n");
    }
}

// Best-effort sweep of hook DLLs and 32-bit helpers left behind by previous
// versions (including the pre-versioned "AlwaysOnTopHook.dll"). Whichever ones are still mapped
// into some other process simply fail to delete here and get tried again
// next launch - harmless either way.
void CleanupStaleHookDlls()
{
    const std::wstring directory = GetExecutableDirectory();
    if (directory.empty()) {
        return;
    }

    const std::wstring patterns[] = {
        std::wstring(kHookDllPrefix) + L"*.dll", std::wstring(kHelper32Prefix) + L"*.exe"};
    for (const std::wstring& pattern : patterns) {
        WIN32_FIND_DATAW findData = {};
        HANDLE findHandle = FindFirstFileW((directory + L"\\" + pattern).c_str(), &findData);
        if (findHandle == INVALID_HANDLE_VALUE) {
            continue;
        }

        do {
            if (wcscmp(findData.cFileName, kHookDllName) != 0 && !IsCurrentHelper32File(findData.cFileName)) {
                DeleteFileW((directory + L"\\" + findData.cFileName).c_str());
            }
        } while (FindNextFileW(findHandle, &findData));

        FindClose(findHandle);
    }
}

// Full teardown: unhooks and restores every window this app had hidden, since
// nothing else will get the chance to unhide them once we're gone for good.
void UnloadHookModule()
{
    StopHelper32();

    if (g_stopHooks != nullptr) {
        g_stopHooks();
        g_stopHooks = nullptr;
    }

    if (g_hookModule != nullptr) {
        FreeLibrary(g_hookModule);
        g_hookModule = nullptr;
    }

    g_startHooks = nullptr;
    g_unhookOnly = nullptr;
}

// Releases the DLL for a self-update without touching window state: the
// relaunched process picks the same windows back up, so hidden windows must
// stay hidden and system menu items must stay put across the swap. Falls
// back to the full teardown if the new export isn't present (e.g. updating
// from an older build that predates it).
void UnloadHookModuleForUpdate()
{
    g_handedOver = true;
    StopHelper32();

    if (g_unhookOnly != nullptr) {
        g_unhookOnly();
        g_stopHooks = nullptr;
    } else if (g_stopHooks != nullptr) {
        g_stopHooks();
        g_stopHooks = nullptr;
    }

    if (g_hookModule != nullptr) {
        FreeLibrary(g_hookModule);
        g_hookModule = nullptr;
    }

    g_startHooks = nullptr;
    g_unhookOnly = nullptr;
}

// A popup menu drawn by Windows itself, with icons in the current theme's text
// color and sized for the monitor it opens on. Build one each time it's shown.
class PopupMenu {
public:
    explicit PopupMenu(POINT position) : menu_(CreatePopupMenu()), position_(position)
    {
        UINT dpiX = USER_DEFAULT_SCREEN_DPI;
        UINT dpiY = USER_DEFAULT_SCREEN_DPI;
        GetDpiForMonitor(MonitorFromPoint(position, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dpiX, &dpiY);
        iconSize_ = GetSystemMetricsForDpi(SM_CXSMICON, dpiX);
        iconColor_ = IsSystemDarkModeEnabled() ? kDarkText : GetSysColor(COLOR_MENUTEXT);
    }

    ~PopupMenu()
    {
        DestroyMenu(menu_);
        for (HBITMAP bitmap : bitmaps_) {
            DeleteObject(bitmap);
        }
    }

    PopupMenu(const PopupMenu&) = delete;
    PopupMenu& operator=(const PopupMenu&) = delete;

    void AddItem(UINT id, const wchar_t* text, wchar_t glyph)
    {
        AppendMenuW(menu_, MF_STRING, id, text);
        HBITMAP bitmap = CreateGlyphBitmap(glyph, iconSize_, iconSize_, iconColor_);
        if (bitmap == nullptr) {
            return;
        }
        bitmaps_.push_back(bitmap);
        MENUITEMINFOW info = {};
        info.cbSize = sizeof(info);
        info.fMask = MIIM_BITMAP;
        info.hbmpItem = bitmap;
        SetMenuItemInfoW(menu_, id, FALSE, &info);
    }

    void AddSeparator() { AppendMenuW(menu_, MF_SEPARATOR, 0, nullptr); }

    void SetDefault(UINT id) { SetMenuDefaultItem(menu_, id, FALSE); }

    // Returns the chosen command, or 0 if the menu was dismissed.
    [[nodiscard]] UINT Show()
    {
        SetForegroundWindow(g_hostWindow);
        const UINT command = static_cast<UINT>(TrackPopupMenu(
            menu_,
            TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
            position_.x,
            position_.y,
            0,
            g_hostWindow,
            nullptr));
        PostMessageW(g_hostWindow, WM_NULL, 0, 0);
        return command;
    }

private:
    HMENU menu_;
    POINT position_;
    int iconSize_ = 16;
    COLORREF iconColor_ = 0;
    std::vector<HBITMAP> bitmaps_;
};

[[nodiscard]] bool IsProcessElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }

    TOKEN_ELEVATION elevation = {};
    DWORD size = 0;
    const bool elevated =
        GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) &&
        elevation.TokenIsElevated != 0;
    CloseHandle(token);
    return elevated;
}

// Theming and closing, the same for all our dialogs.
INT_PTR HandleCommonDialogMessage(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        return HandleDialogColor(dialog, reinterpret_cast<HDC>(wParam));

    case WM_SETTINGCHANGE:
        if (IsThemeChange(message, lParam)) {
            ApplyDialogTheme(dialog);
        }
        break;

    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        break;

    default:
        break;
    }

    return FALSE;
}

struct MessageDialogContent {
    const wchar_t* text;
    const wchar_t* icon; // IDI_INFORMATION and so on.
};

INT_PTR CALLBACK MessageDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_INITDIALOG: {
        const auto& content = *reinterpret_cast<const MessageDialogContent*>(lParam);
        HWND textControl = GetDlgItem(dialog, IDC_MESSAGE_TEXT);
        HWND iconControl = GetDlgItem(dialog, IDC_MESSAGE_ICON);
        SetWindowTextW(textControl, content.text);
        HICON icon = nullptr;
        if (SUCCEEDED(LoadIconMetric(nullptr, content.icon, LIM_LARGE, &icon))) {
            SendMessageW(iconControl, STM_SETICON, reinterpret_cast<WPARAM>(icon), 0);
        }

        const auto getRect = [dialog](HWND control) {
            RECT rect = {};
            GetWindowRect(control, &rect);
            MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&rect), 2);
            return rect;
        };
        const RECT textRect = getRect(textControl);
        const RECT iconRect = getRect(iconControl);
        const int iconHeight = iconRect.bottom - iconRect.top;

        RECT needed = {0, 0, textRect.right - textRect.left, 0};
        HDC dc = GetDC(textControl);
        HGDIOBJ oldFont = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(textControl, WM_GETFONT, 0, 0)));
        DrawTextW(dc, content.text, -1, &needed, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, oldFont);
        ReleaseDC(textControl, dc);

        // Short text is centered on the icon; long text makes the dialog taller.
        const int extra = (std::max)(0, static_cast<int>(needed.bottom) - iconHeight);
        const int textTop = iconRect.top + (std::max)(0, (iconHeight - static_cast<int>(needed.bottom)) / 2);
        SetWindowPos(
            textControl, nullptr, textRect.left, textTop, textRect.right - textRect.left, needed.bottom,
            SWP_NOZORDER | SWP_NOACTIVATE);
        HWND button = GetDlgItem(dialog, IDOK);
        const RECT buttonRect = getRect(button);
        SetWindowPos(
            button, nullptr, buttonRect.left, buttonRect.top + extra, 0, 0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        RECT window = {};
        GetWindowRect(dialog, &window);
        SetWindowPos(
            dialog, HWND_TOPMOST, window.left, window.top - extra / 2, window.right - window.left,
            window.bottom - window.top + extra, SWP_NOACTIVATE);

        ApplyDialogTheme(dialog);
        return TRUE;
    }

    case WM_DESTROY:
        DestroyIcon(reinterpret_cast<HICON>(SendDlgItemMessageW(dialog, IDC_MESSAGE_ICON, STM_SETICON, 0, 0)));
        break;

    default:
        break;
    }

    return HandleCommonDialogMessage(dialog, message, wParam, lParam);
}

// Like MessageBoxW with an OK button, which can't be shown in the dark theme.
void ShowMessage(const std::wstring& text, UINT type)
{
    const MessageDialogContent content = {
        text.c_str(),
        type == MB_ICONERROR ? IDI_ERROR : type == MB_ICONWARNING ? IDI_WARNING : IDI_INFORMATION};
    MessageBeep(type);
    if (DialogBoxParamW(
            g_instance,
            MAKEINTRESOURCEW(IDD_MESSAGE),
            g_hostWindow,
            MessageDialogProc,
            reinterpret_cast<LPARAM>(&content)) == -1) {
        MessageBoxW(g_hostWindow, text.c_str(), L"AlwaysOnTop", type | MB_OK);
    }
}

void ShowStartupError()
{
    ShowMessage(
        std::wstring(L"Failed to load ") + kHookDllName + L" or install system hooks.\n\nMake sure " +
            kHookDllName + L" is in the same folder as AlwaysOnTop.exe.",
        MB_ICONERROR);
}

void ShowAboutDialog()
{
    DialogBoxW(g_instance, MAKEINTRESOURCEW(IDD_ABOUT), g_hostWindow, AboutDialogProc);
}

void ShowManageDialog()
{
    ShowManageWindow(g_instance, g_hostWindow);
}

void UpdateAboutTitleFont(HWND dialog)
{
    constexpr int kTitlePoints = 14;
    HFONT font = CreateFontW(
        -MulDiv(kTitlePoints, static_cast<int>(GetDpiForWindow(dialog)), 72),
        0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    SendDlgItemMessageW(dialog, IDC_ABOUT_TITLE, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (g_aboutTitleFont != nullptr) {
        DeleteObject(g_aboutTitleFont);
    }
    g_aboutTitleFont = font;
}

INT_PTR CALLBACK AboutDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_DPICHANGED:
        PostMessageW(dialog, kUpdateTitleFontMessage, 0, 0);
        break;

    case kUpdateTitleFontMessage:
        UpdateAboutTitleFont(dialog);
        return TRUE;

    case WM_INITDIALOG: {
        ApplyDialogTheme(dialog);
        UpdateAboutTitleFont(dialog);
        SetWindowPos(dialog, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return TRUE;
    }

    default:
        break;
    }

    return HandleCommonDialogMessage(dialog, message, wParam, lParam);
}

// Returns an icon this process owns (the caller destroys it): the process
// executable's own icon, falling back to the window's icon, then a generic one.
[[nodiscard]] HICON LoadHiddenWindowIcon(HWND hwnd, const std::wstring& processPath)
{
    HICON icon = nullptr;
    if (!processPath.empty() &&
        ExtractIconExW(processPath.c_str(), 0, nullptr, &icon, 1) > 0 &&
        icon != nullptr) {
        return icon;
    }

    // Window/class icons belong to the other process and may go away with it,
    // so take our own copy.
    DWORD_PTR windowIcon = 0;
    if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 200, &windowIcon) &&
        windowIcon != 0) {
        return CopyIcon(reinterpret_cast<HICON>(windowIcon));
    }

    const auto classIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
    if (classIcon != nullptr) {
        return CopyIcon(classIcon);
    }

    return CopyIcon(LoadIconW(nullptr, IDI_APPLICATION));
}

[[nodiscard]] NOTIFYICONDATAW MakeHiddenTrayIconData(const HiddenTrayIcon& entry)
{
    NOTIFYICONDATAW data = {};
    data.cbSize = sizeof(data);
    data.hWnd = g_hostWindow;
    data.uID = entry.id;
    return data;
}

void AddHiddenTrayIcon(HWND hwnd)
{
    const std::wstring processPath = GetWindowProcessPath(hwnd);
    const std::wstring name = GetProcessDisplayName(processPath);

    wchar_t title[128] = {};
    GetWindowTextW(hwnd, title, static_cast<int>(std::size(title)));

    std::wstring tip = name.empty() ? std::wstring(title) : name;
    if (!name.empty() && title[0] != L'\0' && name != title) {
        tip += L"\n";
        tip += title;
    }
    tip += L"\nHidden - click to restore";

    const HiddenTrayIcon entry = {hwnd, g_nextHiddenTrayIconId++, LoadHiddenWindowIcon(hwnd, processPath)};

    NOTIFYICONDATAW data = MakeHiddenTrayIconData(entry);
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    data.uCallbackMessage = kTrayCallbackMessage;
    data.hIcon = entry.icon;
    wcsncpy_s(data.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &data);

    g_hiddenTrayIcons.push_back(entry);
}

void RemoveHiddenTrayIcon(const HiddenTrayIcon& entry)
{
    NOTIFYICONDATAW data = MakeHiddenTrayIconData(entry);
    Shell_NotifyIconW(NIM_DELETE, &data);
    if (entry.icon != nullptr) {
        DestroyIcon(entry.icon);
    }
}

void RemoveAllHiddenTrayIcons()
{
    for (const HiddenTrayIcon& entry : g_hiddenTrayIcons) {
        RemoveHiddenTrayIcon(entry);
    }
    g_hiddenTrayIcons.clear();
}

BOOL CALLBACK CollectHiddenWindowsProc(HWND hwnd, LPARAM lParam)
{
    // A window its own app has since shown again still carries our property,
    // but there's nothing left to restore from the tray.
    if (IsHiddenInTray(hwnd) && !IsWindowVisible(hwnd)) {
        reinterpret_cast<std::vector<HWND>*>(lParam)->push_back(hwnd);
    }
    return TRUE;
}

// Brings the outlines of pinned windows up to date, and makes the per-window
// tray icons match the set of windows currently hidden in the tray by us: adds
// icons for newly hidden windows and drops icons for ones that were restored,
// shown again by their own app, or destroyed.
void SyncHiddenTrayIcons()
{
    std::vector<HWND> hidden;
    EnumWindows(CollectHiddenWindowsProc, reinterpret_cast<LPARAM>(&hidden));

    std::erase_if(g_hiddenTrayIcons, [&](const HiddenTrayIcon& entry) {
        if (std::find(hidden.begin(), hidden.end(), entry.window) != hidden.end()) {
            return false;
        }
        RemoveHiddenTrayIcon(entry);
        return true;
    });

    for (HWND hwnd : hidden) {
        const bool known = std::any_of(
            g_hiddenTrayIcons.begin(),
            g_hiddenTrayIcons.end(),
            [hwnd](const HiddenTrayIcon& entry) { return entry.window == hwnd; });
        if (!known) {
            AddHiddenTrayIcon(hwnd);
        }
    }

    const bool anyPinned = SyncPinnedWindows();

    // Only poll while there is something to keep in sync; the hook DLL's
    // notification restarts it when a window is next hidden or pinned.
    if (g_hiddenTrayIcons.empty() && !anyPinned) {
        KillTimer(g_hostWindow, kHiddenTraySyncTimerId);
    } else {
        SetTimer(g_hostWindow, kHiddenTraySyncTimerId, kHiddenTraySyncIntervalMs, nullptr);
    }
}

void RemoveTrayIcon()
{
    if (g_hostWindow != nullptr) {
        Shell_NotifyIconW(NIM_DELETE, &g_trayIcon);
    }
}

void ShowBalloonNotification(const std::wstring& title, const std::wstring& text)
{
    g_trayIcon.uFlags |= NIF_INFO;
    wcscpy_s(g_trayIcon.szInfoTitle, title.c_str());
    wcscpy_s(g_trayIcon.szInfo, text.c_str());
    g_trayIcon.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &g_trayIcon);
    g_trayIcon.uFlags &= ~NIF_INFO;
}

// Freshly downloaded executables commonly get a brief exclusive lock from
// antivirus real-time scanning; retry for a couple of seconds instead of
// treating that transient sharing violation as a hard failure.
[[nodiscard]] bool MoveFileWithRetry(const std::wstring& from, const std::wstring& to)
{
    constexpr int kAttempts = 10;
    constexpr DWORD kRetryDelayMs = 200;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return true;
        }
        Sleep(kRetryDelayMs);
    }
    return false;
}

// Swaps the running exe for a freshly downloaded one, drops the freshly
// downloaded hook DLL in under its own versioned name, and relaunches.
//
// AlwaysOnTopHook-<version>.dll is injected into essentially every
// window-owning process on the desktop via the global hooks, and Windows only
// releases each process's mapping of it lazily - the next time that process
// happens to pump a hook-relevant message, which for idle background
// processes may not happen for a long time. Renaming/overwriting the DLL in
// place can then fail with ERROR_ACCESS_DENIED for as long as any other
// process still has the old copy mapped. Since each version has its own
// filename (see the CMake target), an update never touches the old DLL at
// all - it only ever adds a new file, which nothing else could possibly have
// open yet. The exe has no such problem (nothing but this process ever loads
// it), so it's still swapped in place by renaming the current one aside.
void ApplyStagedUpdate(
    const std::wstring& stagedExePath,
    const std::wstring& stagedDllPath,
    const std::wstring& newDllPath,
    bool manual)
{
    const std::wstring directory = GetExecutableDirectory();
    if (directory.empty()) {
        return;
    }

    const std::wstring exePath = directory + L"\\AlwaysOnTop.exe";
    const std::wstring exeOldPath = exePath + L".old";

    // Unhook without touching window state before handing off to the
    // relaunched process, so the old and new process don't both have active
    // hooks during the changeover.
    UnloadHookModuleForUpdate();

    DeleteFileW(exeOldPath.c_str());
    MoveFileExW(exePath.c_str(), exeOldPath.c_str(), MOVEFILE_REPLACE_EXISTING);

    const bool exeMoved = MoveFileWithRetry(stagedExePath, exePath);
    const bool dllMoved = exeMoved && MoveFileWithRetry(stagedDllPath, newDllPath);

    if (!exeMoved || !dllMoved) {
        // Don't leave the install with no usable exe, and don't leave a
        // half-applied new DLL lying around either.
        MoveFileExW(exeOldPath.c_str(), exePath.c_str(), MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(newDllPath.c_str());

        // We're staying on this process (no relaunch), so re-install the
        // hooks we released above - otherwise a failed update silently
        // leaves the app running with no Always on Top/Hide Window support
        // until the user notices and restarts it themselves.
        g_handedOver = false;
        if (LoadHookModule()) {
            g_startHooks();
            StartHelper32OrLog();
        }

        ShowBalloonNotification(
            L"AlwaysOnTop update failed",
            L"Couldn't install the update - still running the current version. "
            L"It will try again at the next check.");
        return;
    }

    std::wstring commandLine = L"\"" + exePath + L"\"";
    if (manual) {
        commandLine += L" ";
        commandLine += kUpdatedManuallyArgument;
    }
    STARTUPINFOW startupInfo = {};
    startupInfo.cb = sizeof(startupInfo);
    PROCESS_INFORMATION processInfo = {};
    if (CreateProcessW(
            exePath.c_str(),
            commandLine.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            directory.c_str(),
            &startupInfo,
            &processInfo)) {
        CloseHandle(processInfo.hThread);
        CloseHandle(processInfo.hProcess);
    }

    DeleteFileW(exeOldPath.c_str());
    // The now-unused old-versioned DLL is left in place - it may still be
    // mapped into other processes; CleanupStaleHookDlls sweeps it up later.

    DestroyWindow(g_hostWindow);
}

// Relaunches through UAC so the hooks can reach elevated windows (Task
// Manager, admin consoles, ...), which a non-elevated process's hooks never
// get loaded into. Hands off the same way a self-update does: hidden windows
// stay hidden and the new instance picks them back up.
void RestartElevated()
{
    const std::wstring directory = GetExecutableDirectory();
    if (directory.empty()) {
        return;
    }

    const std::wstring exePath = directory + L"\\AlwaysOnTop.exe";
    SHELLEXECUTEINFOW executeInfo = {};
    executeInfo.cbSize = sizeof(executeInfo);
    executeInfo.fMask = SEE_MASK_NOASYNC;
    executeInfo.hwnd = g_hostWindow;
    executeInfo.lpVerb = L"runas";
    executeInfo.lpFile = exePath.c_str();
    executeInfo.lpDirectory = directory.c_str();
    executeInfo.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&executeInfo)) {
        // ERROR_CANCELLED just means the user declined the UAC prompt.
        if (GetLastError() != ERROR_CANCELLED) {
            ShowMessage(L"Couldn't restart AlwaysOnTop as administrator.", MB_ICONWARNING);
        }
        return;
    }

    // The new instance waits on the single-instance mutex before hooking, so
    // there's no window where both processes have hooks installed.
    UnloadHookModuleForUpdate();
    DestroyWindow(g_hostWindow);
}

void HandleUpdateResult(const UpdateResult& result)
{
    if (result.hasError) {
        if (result.manual) {
            ShowMessage(result.message, MB_ICONWARNING);
        }
        return;
    }

    if (result.upToDate) {
        if (result.manual) {
            ShowMessage(L"You're on the latest version (" + result.version + L").", MB_ICONINFORMATION);
        }
        return;
    }

    if (result.readyToInstall) {
        const std::wstring directory = GetExecutableDirectory();
        const std::wstring newDllPath = directory + L"\\" + kHookDllPrefix + L"-" +
            StripVersionTagPrefix(result.version) + L".dll";

        // The new version reports the update once it's running. A notification
        // from here would vanish along with our tray icon.
        ApplyStagedUpdate(result.stagedExePath, result.stagedDllPath, newDllPath, result.manual);
    }
}

// A self-update leaves the previous exe behind, as it can't be deleted while
// it's still running. Cleans it up, and returns true if there was one, meaning
// that this is the first start after an update.
[[nodiscard]] bool RemovePreviousVersion()
{
    const std::wstring oldPath = GetExecutableDirectory() + L"\\AlwaysOnTop.exe.old";
    constexpr int kAttempts = 15;
    constexpr DWORD kRetryDelayMs = 200;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        if (DeleteFileW(oldPath.c_str())) {
            return true;
        }
        if (GetLastError() == ERROR_FILE_NOT_FOUND) {
            return false;
        }
        Sleep(kRetryDelayMs); // The previous version is still shutting down.
    }
    return false;
}

void ReportUpdated(bool manual)
{
    if (manual) {
        ShowMessage(L"AlwaysOnTop was updated to version " AOT_VERSION_STRING_W L".", MB_ICONINFORMATION);
    } else {
        ShowBalloonNotification(L"AlwaysOnTop was updated", L"You now have version " AOT_VERSION_STRING_W L".");
    }
}

void ShowTrayMenu()
{
    POINT cursor = {};
    GetCursorPos(&cursor);

    UINT command = 0;
    {
        PopupMenu menu(cursor);
        menu.AddItem(kManageMenuId, kManageMenuText, kManageGlyph);
        menu.AddItem(kSettingsMenuId, kSettingsMenuText, kSettingsGlyph);
        menu.AddSeparator();
        // Pointless once elevated, and there's no going back down from here.
        if (!g_elevated) {
            menu.AddItem(kRestartElevatedMenuId, kRestartElevatedMenuText, kElevateGlyph);
        }
        menu.AddItem(kCheckUpdatesMenuId, kCheckUpdatesMenuText, kUpdateGlyph);
        menu.AddItem(kDonateMenuId, kDonateMenuText, kDonateGlyph);
        menu.AddItem(kAboutMenuId, kAboutMenuText, kAboutGlyph);
        menu.AddSeparator();
        menu.AddItem(kQuitMenuId, kQuitMenuText, kQuitGlyph);
        command = menu.Show();
    }

    if (command != 0) {
        PostMessageW(g_hostWindow, WM_COMMAND, command, 0);
    }
}

void RestoreHiddenWindowFromTray(HWND hwnd)
{
    if (IsWindow(hwnd) && IsHidden(hwnd)) {
        UnhideWindow(hwnd);
        SetForegroundWindow(hwnd);
    }
    SyncHiddenTrayIcons();
}

void ShowHiddenTrayIconMenu(HWND hwnd)
{
    POINT cursor = {};
    GetCursorPos(&cursor);

    UINT command = 0;
    {
        PopupMenu menu(cursor);
        menu.AddItem(kRestoreHiddenMenuId, L"&Restore Window", kRestoreGlyph);
        menu.AddItem(kManageMenuId, kManageMenuText, kManageGlyph);
        menu.SetDefault(kRestoreHiddenMenuId);
        command = menu.Show();
    }

    if (command == kRestoreHiddenMenuId) {
        RestoreHiddenWindowFromTray(hwnd);
    } else if (command == kManageMenuId) {
        ShowManageDialog();
    }
}

void HandleHiddenTrayIconEvent(UINT iconId, UINT mouseMessage)
{
    const auto entry = std::find_if(
        g_hiddenTrayIcons.begin(),
        g_hiddenTrayIcons.end(),
        [iconId](const HiddenTrayIcon& icon) { return icon.id == iconId; });
    if (entry == g_hiddenTrayIcons.end()) {
        return;
    }

    const HWND window = entry->window;
    if (mouseMessage == WM_LBUTTONUP) {
        RestoreHiddenWindowFromTray(window);
    } else if (mouseMessage == WM_RBUTTONUP) {
        ShowHiddenTrayIconMenu(window);
    }
}

// Explorer restarted, taking every notification icon with it.
void ReAddTrayIcons()
{
    Shell_NotifyIconW(NIM_ADD, &g_trayIcon);
    RemoveAllHiddenTrayIcons();
    SyncHiddenTrayIcons();
}

void ReportWindowRefused()
{
    ShowBalloonNotification(
        L"Couldn't change that window",
        g_elevated ? L"The app isn't responding, or doesn't allow it."
                   : L"It probably runs as administrator. Choose Restart as Administrator in the tray menu to include "
                     L"such windows.");
}

void HandleHotkey(int action)
{
    if (action == kHotkeyManage) {
        ShowManageDialog();
        return;
    }
    if (action == kHotkeyBoss) {
        if (GetSettings().bossApps.empty()) {
            ShowBalloonNotification(
                L"The boss key has nothing to hide yet",
                L"Choose apps for it in Manage Windows, from the menu at the end of each row.");
        } else if (!ToggleBossKey()) {
            MessageBeep(MB_ICONWARNING);
        }
        SyncHiddenTrayIcons();
        return;
    }

    // From a dialog, this applies to the window it belongs to.
    const HWND window = GetAncestor(GetForegroundWindow(), GA_ROOTOWNER);
    if (window == nullptr || !IsOpenWindow(window)) {
        MessageBeep(MB_ICONWARNING);
        return;
    }
    const bool done = action == kHotkeyHide ? HideManagedWindow(window, HideKind::Tray)
        : IsPinned(window)                  ? UnpinWindow(window)
                                            : PinWindow(window);
    if (!done) {
        ReportWindowRefused();
    }
    SyncHiddenTrayIcons();
}

LRESULT CALLBACK HostWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    // Registered messages have runtime ids, so they can't be switch cases.
    if (message != 0 && message == g_hiddenStateChangedMessage) {
        SyncHiddenTrayIcons();
        return 0;
    }
    if (message != 0 && message == g_showManageWindowMessage) {
        ShowManageDialog();
        return 0;
    }
    if (message != 0 && message == g_taskbarCreatedMessage) {
        ReAddTrayIcons();
        return 0;
    }

    switch (message) {
    case kTrayCallbackMessage:
        if (wParam != kMainTrayIconId) {
            HandleHiddenTrayIconEvent(static_cast<UINT>(wParam), LOWORD(lParam));
        } else if (LOWORD(lParam) == WM_RBUTTONUP) {
            ShowTrayMenu();
        } else if (LOWORD(lParam) == WM_LBUTTONUP) {
            ShowManageDialog();
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case kAboutMenuId:
            ShowAboutDialog();
            return 0;
        case kManageMenuId:
            ShowManageDialog();
            return 0;
        case kSettingsMenuId:
            ShowSettingsWindow(g_instance, hwnd);
            return 0;
        case kDonateMenuId:
            ShowDonateWindow(g_instance, hwnd);
            return 0;
        case kCheckUpdatesMenuId:
            CheckForUpdatesAsync(hwnd, true);
            return 0;
        case kRestartElevatedMenuId:
            RestartElevated();
            return 0;
        case kQuitMenuId:
            DestroyWindow(hwnd);
            return 0;
        default:
            break;
        }
        break;

    case WM_HOTKEY:
        HandleHotkey(static_cast<int>(wParam));
        return 0;

    case kWindowRefusedMessage:
        ReportWindowRefused();
        return 0;

    case WM_DWMCOLORIZATIONCOLORCHANGED:
        RefreshOutlineColor();
        break;

    case kUpdateResultMessage: {
        std::unique_ptr<UpdateResult> result(reinterpret_cast<UpdateResult*>(lParam));
        if (result != nullptr) {
            HandleUpdateResult(*result);
        }
        return 0;
    }

    case kUpdatedMessage:
        ReportUpdated(wParam != 0);
        return 0;

    case WM_TIMER:
        if (wParam == kUpdateCheckTimerId) {
            CheckForUpdatesAsync(hwnd, false);
        } else if (wParam == kHiddenTraySyncTimerId) {
            SyncHiddenTrayIcons();
        }
        return 0;

    case WM_SETTINGCHANGE:
        if (IsThemeChange(message, lParam)) {
            RefreshMenuTheme();
        }
        break;

    case WM_DESTROY:
        KillTimer(hwnd, kUpdateCheckTimerId);
        KillTimer(hwnd, kHiddenTraySyncTimerId);
        UnregisterHotkeys(hwnd);
        StopAutoPin();
        if (!g_handedOver) {
            RemoveWindowEffects();
        }
        RemoveAllHiddenTrayIcons();
        RemoveTrayIcon();
        if (g_appIcon != nullptr) {
            DestroyIcon(g_appIcon);
            g_appIcon = nullptr;
        }
        if (g_aboutTitleFont != nullptr) {
            DeleteObject(g_aboutTitleFont);
            g_aboutTitleFont = nullptr;
        }
        if (g_darkDialogBrush != nullptr) {
            DeleteObject(g_darkDialogBrush);
            g_darkDialogBrush = nullptr;
        }
        UnloadHookModule();
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

[[nodiscard]] bool RegisterHostWindowClass()
{
    WNDCLASSW windowClass = {};
    windowClass.lpfnWndProc = HostWindowProc;
    windowClass.hInstance = g_instance;
    windowClass.lpszClassName = kWindowClassName;
    windowClass.hIcon = LoadIconW(g_instance, MAKEINTRESOURCEW(IDI_APP_ICON));
    return RegisterClassW(&windowClass) != 0;
}

[[nodiscard]] bool CreateHostWindow()
{
    g_hostWindow = CreateWindowExW(
        0,
        kWindowClassName,
        L"AlwaysOnTop Host",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        nullptr,
        nullptr,
        g_instance,
        nullptr);

    return g_hostWindow != nullptr;
}

[[nodiscard]] bool CreateTrayIcon()
{
    // The size the tray actually shows, rather than a bigger one scaled down.
    if (FAILED(LoadIconMetric(g_instance, MAKEINTRESOURCEW(IDI_APP_ICON), LIM_SMALL, &g_appIcon))) {
        g_appIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }
    g_elevated = IsProcessElevated();

    g_trayIcon = {};
    g_trayIcon.cbSize = sizeof(g_trayIcon);
    g_trayIcon.hWnd = g_hostWindow;
    g_trayIcon.uID = kMainTrayIconId;
    g_trayIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_trayIcon.uCallbackMessage = kTrayCallbackMessage;
    g_trayIcon.hIcon = g_appIcon;
    wcscpy_s(
        g_trayIcon.szTip,
        g_elevated ? L"AlwaysOnTop (Administrator) - right-click title bars to pin or hide windows"
                   : L"AlwaysOnTop - right-click title bars to pin or hide windows");

    return Shell_NotifyIconW(NIM_ADD, &g_trayIcon) != FALSE;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int)
{
    g_instance = instance;

    // First, since even the "already running" message is themed.
    INITCOMMONCONTROLSEX commonControls = {};
    commonControls.dwSize = sizeof(commonControls);
    commonControls.dwICC = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&commonControls);
    AllowSystemTheme();

    // A self-update relaunches the new exe right as the old instance is
    // tearing down; retry briefly instead of immediately reporting "already
    // running" so that race doesn't strand the user on the old version.
    HANDLE mutex = nullptr;
    for (int attempt = 0; attempt < 20; ++attempt) {
        mutex = CreateMutexW(nullptr, TRUE, kMutexName);
        if (mutex != nullptr && GetLastError() != ERROR_ALREADY_EXISTS) {
            break;
        }
        if (mutex != nullptr) {
            CloseHandle(mutex);
            mutex = nullptr;
        }
        Sleep(100);
    }

    if (mutex == nullptr) {
        ShowMessage(L"AlwaysOnTop is already running.", MB_ICONINFORMATION);
        return 0;
    }

    // For the shell icons and names in Manage Windows.
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
        OutputDebugStringW(L"AlwaysOnTop: COM unavailable, Manage Windows will lack some icons\n");
    }

    if (!RegisterHostWindowClass() || !CreateHostWindow() || !CreateTrayIcon()) {
        CloseHandle(mutex);
        return 1;
    }

    if (!LoadHookModule() || !g_startHooks()) {
        ShowStartupError();
        DestroyWindow(g_hostWindow);
        CloseHandle(mutex);
        return 1;
    }

    StartHelper32OrLog();
    CleanupStaleHookDlls();

    // The hook DLL posts from inside other processes, some possibly at a
    // lower integrity level, so let its messages through UIPI;
    // TaskbarCreated likewise needs letting through when we run elevated.
    g_hiddenStateChangedMessage = RegisterWindowMessageW(kHiddenStateChangedMessageName);
    g_showManageWindowMessage = RegisterWindowMessageW(kShowManageWindowMessageName);
    g_taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
    ChangeWindowMessageFilterEx(g_hostWindow, g_hiddenStateChangedMessage, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_hostWindow, g_showManageWindowMessage, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_hostWindow, g_taskbarCreatedMessage, MSGFLT_ALLOW, nullptr);

    // Also picks up windows a previous instance left hidden or pinned (e.g.
    // across a self-update).
    SyncHiddenTrayIcons();
    ApplyAutoPin();
    RegisterHotkeys(g_hostWindow);

    if (RemovePreviousVersion()) {
        const bool manual = wcsstr(commandLine, kUpdatedManuallyArgument) != nullptr;
        PostMessageW(g_hostWindow, kUpdatedMessage, manual ? 1 : 0, 0);
    }

    CheckForUpdatesAsync(g_hostWindow, false);
    SetTimer(g_hostWindow, kUpdateCheckTimerId, kUpdateCheckIntervalMs, nullptr);

    MSG message = {};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    CloseHandle(mutex);
    return static_cast<int>(message.wParam);
}