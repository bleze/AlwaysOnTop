#include "AlwaysOnTop/Shared.h"
#include "AlwaysOnTop/Version.h"

#include "Updater.h"
#include "resource.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace {

constexpr UINT kTrayCallbackMessage = WM_APP + 1;
constexpr UINT kAboutMenuId = 1000;
constexpr UINT kQuitMenuId = 1001;
constexpr UINT kManageMenuId = 1002;
constexpr UINT kCheckUpdatesMenuId = 1003;
constexpr UINT kRestoreHiddenMenuId = 1005;
constexpr UINT kRestartElevatedMenuId = 1006;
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
constexpr int kMenuIconSize = 16;
constexpr int kMenuItemHeight = 22;
constexpr wchar_t kAboutMenuText[] = L"&About AlwaysOnTop...";
constexpr wchar_t kManageMenuText[] = L"&Manage Windows...";
constexpr wchar_t kCheckUpdatesMenuText[] = L"Check for &Updates";
constexpr wchar_t kRestartElevatedMenuText[] = L"Restart as &Administrator";
constexpr wchar_t kQuitMenuText[] = L"&Quit";
constexpr UINT_PTR kUpdateCheckTimerId = 1;
constexpr UINT kUpdateCheckIntervalMs = 24 * 60 * 60 * 1000;
// Catches hidden windows that were destroyed or shown again by their own app,
// neither of which notifies us.
constexpr UINT_PTR kHiddenTraySyncTimerId = 2;
constexpr UINT kHiddenTraySyncIntervalMs = 2000;

using StartHooksFn = bool (*)();
using StopHooksFn = void (*)();
using UnhookOnlyFn = void (*)();

HINSTANCE g_instance = nullptr;
HWND g_hostWindow = nullptr;
NOTIFYICONDATAW g_trayIcon = {};
HMENU g_trayMenu = nullptr;
HICON g_appIcon = nullptr;
HICON g_quitIcon = nullptr;
HICON g_manageIcon = nullptr;
HICON g_updateIcon = nullptr;
HICON g_shieldIcon = nullptr;
HMODULE g_hookModule = nullptr;
StartHooksFn g_startHooks = nullptr;
StopHooksFn g_stopHooks = nullptr;
UnhookOnlyFn g_unhookOnly = nullptr;
HBRUSH g_darkDialogBrush = nullptr;
UINT g_hiddenStateChangedMessage = 0;
UINT g_taskbarCreatedMessage = 0;

struct HiddenTrayIcon {
    HWND window;
    UINT id;
    HICON icon;
};

std::vector<HiddenTrayIcon> g_hiddenTrayIcons;
UINT g_nextHiddenTrayIconId = kFirstHiddenTrayIconId;

INT_PTR CALLBACK AboutDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);
INT_PTR CALLBACK ManageDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam);

[[nodiscard]] bool IsSystemDarkModeEnabled()
{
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

void ApplyDarkListView(HWND listView, bool dark)
{
    if (dark) {
        SetWindowTheme(listView, L"DarkMode_Explorer", nullptr);
        ListView_SetBkColor(listView, RGB(32, 32, 32));
        ListView_SetTextColor(listView, RGB(240, 240, 240));
        ListView_SetTextBkColor(listView, RGB(32, 32, 32));
    } else {
        SetWindowTheme(listView, L"Explorer", nullptr);
        ListView_SetBkColor(listView, GetSysColor(COLOR_WINDOW));
        ListView_SetTextColor(listView, GetSysColor(COLOR_WINDOWTEXT));
        ListView_SetTextBkColor(listView, GetSysColor(COLOR_WINDOW));
    }
}

void DrawOwnerButton(const DRAWITEMSTRUCT& item, bool dark)
{
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool isDefault = item.CtlID == IDOK;

    const COLORREF fill = dark
        ? (pressed ? RGB(20, 20, 20) : RGB(51, 51, 51))
        : (pressed ? RGB(200, 200, 200) : RGB(225, 225, 225));
    const COLORREF border = isDefault
        ? RGB(0, 120, 215)
        : (dark ? RGB(90, 90, 90) : RGB(160, 160, 160));
    const COLORREF text = dark ? RGB(240, 240, 240) : RGB(0, 0, 0);

    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, isDefault ? 2 : 1, border);
    HBRUSH oldBrush = static_cast<HBRUSH>(SelectObject(item.hDC, brush));
    HPEN oldPen = static_cast<HPEN>(SelectObject(item.hDC, pen));

    Rectangle(item.hDC, item.rcItem.left, item.rcItem.top, item.rcItem.right, item.rcItem.bottom);

    SelectObject(item.hDC, oldBrush);
    SelectObject(item.hDC, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);

    wchar_t caption[128] = {};
    GetWindowTextW(item.hwndItem, caption, static_cast<int>(std::size(caption)));

    RECT textRect = item.rcItem;
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, text);
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(item.hwndItem, WM_GETFONT, 0, 0));
    HFONT oldFont = static_cast<HFONT>(SelectObject(item.hDC, font));
    DrawTextW(item.hDC, caption, -1, &textRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(item.hDC, oldFont);

    if (focused) {
        RECT focusRect = item.rcItem;
        InflateRect(&focusRect, -3, -3);
        DrawFocusRect(item.hDC, &focusRect);
    }
}

INT_PTR HandleDarkDialogColor(bool dark, HDC hdc)
{
    if (!dark) {
        return FALSE;
    }

    if (g_darkDialogBrush == nullptr) {
        g_darkDialogBrush = CreateSolidBrush(RGB(32, 32, 32));
    }

    SetTextColor(hdc, RGB(240, 240, 240));
    SetBkColor(hdc, RGB(32, 32, 32));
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

// Best-effort sweep of hook DLLs left behind by previous versions (including
// the pre-versioned "AlwaysOnTopHook.dll"). Whichever ones are still mapped
// into some other process simply fail to delete here and get tried again
// next launch - harmless either way.
void CleanupStaleHookDlls()
{
    const std::wstring directory = GetExecutableDirectory();
    if (directory.empty()) {
        return;
    }

    const std::wstring pattern = directory + L"\\" + kHookDllPrefix + L"*.dll";
    WIN32_FIND_DATAW findData = {};
    HANDLE findHandle = FindFirstFileW(pattern.c_str(), &findData);
    if (findHandle == INVALID_HANDLE_VALUE) {
        return;
    }

    do {
        if (wcscmp(findData.cFileName, kHookDllName) != 0) {
            DeleteFileW((directory + L"\\" + findData.cFileName).c_str());
        }
    } while (FindNextFileW(findHandle, &findData));

    FindClose(findHandle);
}

// Full teardown: unhooks and restores every window this app had hidden, since
// nothing else will get the chance to unhide them once we're gone for good.
void UnloadHookModule()
{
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

template <typename DrawGlyphFn>
[[nodiscard]] HICON CreateGlyphIcon(int size, COLORREF color, DrawGlyphFn drawGlyph)
{
    HDC screenDc = GetDC(nullptr);
    HDC colorDc = CreateCompatibleDC(screenDc);
    HDC maskDc = CreateCompatibleDC(screenDc);

    HBITMAP colorBitmap = CreateCompatibleBitmap(screenDc, size, size);
    HBITMAP maskBitmap = CreateBitmap(size, size, 1, 1, nullptr);
    ReleaseDC(nullptr, screenDc);

    HBITMAP oldColorBitmap = static_cast<HBITMAP>(SelectObject(colorDc, colorBitmap));
    HBITMAP oldMaskBitmap = static_cast<HBITMAP>(SelectObject(maskDc, maskBitmap));

    RECT full = {0, 0, size, size};
    FillRect(maskDc, &full, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    FillRect(colorDc, &full, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));

    HPEN colorPen = CreatePen(PS_SOLID, 2, color);
    HPEN maskPen = CreatePen(PS_SOLID, 2, RGB(0, 0, 0));
    HPEN oldColorPen = static_cast<HPEN>(SelectObject(colorDc, colorPen));
    HPEN oldMaskPen = static_cast<HPEN>(SelectObject(maskDc, maskPen));

    drawGlyph(colorDc, size);
    drawGlyph(maskDc, size);

    SelectObject(colorDc, oldColorPen);
    SelectObject(maskDc, oldMaskPen);
    DeleteObject(colorPen);
    DeleteObject(maskPen);

    SelectObject(colorDc, oldColorBitmap);
    SelectObject(maskDc, oldMaskBitmap);
    DeleteDC(colorDc);
    DeleteDC(maskDc);

    ICONINFO iconInfo = {};
    iconInfo.fIcon = TRUE;
    iconInfo.hbmColor = colorBitmap;
    iconInfo.hbmMask = maskBitmap;

    HICON icon = CreateIconIndirect(&iconInfo);

    DeleteObject(colorBitmap);
    DeleteObject(maskBitmap);

    return icon;
}

[[nodiscard]] HICON CreateQuitIcon(int size)
{
    return CreateGlyphIcon(size, RGB(196, 43, 28), [](HDC dc, int s) {
        const int inset = s / 4;
        MoveToEx(dc, inset, inset, nullptr);
        LineTo(dc, s - inset, s - inset);
        MoveToEx(dc, s - inset, inset, nullptr);
        LineTo(dc, inset, s - inset);
    });
}

[[nodiscard]] HICON CreateManageIcon(int size)
{
    return CreateGlyphIcon(size, RGB(60, 110, 200), [](HDC dc, int s) {
        const int left = s / 5;
        const int right = s - s / 5;
        for (int y : {s / 4, s / 2, (s * 3) / 4}) {
            MoveToEx(dc, left, y, nullptr);
            LineTo(dc, right, y);
        }
    });
}

[[nodiscard]] HICON CreateUpdateIcon(int size)
{
    return CreateGlyphIcon(size, RGB(46, 160, 67), [](HDC dc, int s) {
        const int midX = s / 2;
        const int top = s / 5;
        const int bottom = (s * 3) / 5;
        MoveToEx(dc, midX, top, nullptr);
        LineTo(dc, midX, bottom);
        MoveToEx(dc, midX - s / 5, bottom - s / 5, nullptr);
        LineTo(dc, midX, bottom);
        LineTo(dc, midX + s / 5, bottom - s / 5);
        MoveToEx(dc, s / 5, (s * 4) / 5, nullptr);
        LineTo(dc, s - s / 5, (s * 4) / 5);
    });
}

void DrawMenuIconAndText(const DRAWITEMSTRUCT& item, HICON icon, const wchar_t* text)
{
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    HBRUSH background = CreateSolidBrush(GetSysColor(selected ? COLOR_HIGHLIGHT : COLOR_MENU));
    FillRect(item.hDC, &item.rcItem, background);
    DeleteObject(background);

    const int iconX = item.rcItem.left + 6;
    const int iconY = item.rcItem.top +
        (item.rcItem.bottom - item.rcItem.top - kMenuIconSize) / 2;
    if (icon != nullptr) {
        DrawIconEx(item.hDC, iconX, iconY, icon, kMenuIconSize, kMenuIconSize, 0, nullptr, DI_NORMAL);
    }

    RECT textRect = item.rcItem;
    textRect.left += 6 + kMenuIconSize + 8;
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_MENUTEXT));
    HFONT oldFont = static_cast<HFONT>(
        SelectObject(item.hDC, GetStockObject(DEFAULT_GUI_FONT)));
    DrawTextW(item.hDC, text, -1, &textRect, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    SelectObject(item.hDC, oldFont);
}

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

[[nodiscard]] HICON LoadShieldIcon()
{
    SHSTOCKICONINFO info = {};
    info.cbSize = sizeof(info);
    if (FAILED(SHGetStockIconInfo(SIID_SHIELD, SHGSI_ICON | SHGSI_SMALLICON, &info))) {
        return nullptr;
    }
    return info.hIcon;
}

void ShowStartupError()
{
    MessageBoxW(
        nullptr,
        L"Failed to load AlwaysOnTopHook.dll or install system hooks.\n\n"
        L"Make sure AlwaysOnTopHook.dll is in the same folder as AlwaysOnTop.exe.",
        L"AlwaysOnTop",
        MB_ICONERROR | MB_OK);
}

void ShowAboutDialog()
{
    DialogBoxW(g_instance, MAKEINTRESOURCEW(IDD_ABOUT), g_hostWindow, AboutDialogProc);
}

void ShowManageDialog()
{
    DialogBoxW(g_instance, MAKEINTRESOURCEW(IDD_MANAGE), g_hostWindow, ManageDialogProc);
}

INT_PTR CALLBACK AboutDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_INITDIALOG: {
        const bool dark = IsSystemDarkModeEnabled();
        SetWindowLongPtrW(dialog, GWLP_USERDATA, dark ? 1 : 0);
        ApplyDarkTitleBar(dialog, dark);

        SendDlgItemMessageW(
            dialog,
            IDC_ABOUT_TITLE,
            WM_SETFONT,
            reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),
            TRUE);
        SetWindowPos(
            dialog,
            HWND_TOPMOST,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
        return HandleDarkDialogColor(
            GetWindowLongPtrW(dialog, GWLP_USERDATA) != 0,
            reinterpret_cast<HDC>(wParam));

    case WM_DRAWITEM: {
        auto* drawItem = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (drawItem != nullptr && drawItem->CtlType == ODT_BUTTON) {
            DrawOwnerButton(*drawItem, GetWindowLongPtrW(dialog, GWLP_USERDATA) != 0);
            return TRUE;
        }
        break;
    }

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

[[nodiscard]] bool IsExcludedWindowClass(HWND hwnd)
{
    wchar_t className[64] = {};
    if (GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) == 0) {
        return true;
    }

    return wcscmp(className, L"Shell_TrayWnd") == 0 ||
        wcscmp(className, L"Progman") == 0 ||
        wcscmp(className, L"WorkerW") == 0;
}

// Task Manager's topmost state belongs to its own setting (see
// IsTaskManagerWindow), so it's never listed as pinned or unpinned from here.
[[nodiscard]] bool IsPinned(HWND hwnd)
{
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0 && !IsTaskManagerWindow(hwnd);
}

[[nodiscard]] bool IsHidden(HWND hwnd)
{
    return GetPropW(hwnd, kHiddenProp) != nullptr;
}

[[nodiscard]] bool IsHiddenInTray(HWND hwnd)
{
    return IsHidden(hwnd) && GetPropW(hwnd, kHiddenInTrayProp) != nullptr;
}

[[nodiscard]] std::wstring BuildStateText(bool pinned, bool hidden, bool inTray)
{
    const wchar_t* hiddenText = inTray ? L"Hidden in Tray" : L"Hidden";
    if (pinned && hidden) {
        return std::wstring(L"Pinned + ") + hiddenText;
    }
    if (pinned) {
        return L"Pinned";
    }
    if (hidden) {
        return hiddenText;
    }
    return L"";
}

BOOL CALLBACK CollectManagedWindowsProc(HWND hwnd, LPARAM lParam)
{
    auto* windows = reinterpret_cast<std::vector<HWND>*>(lParam);

    if (GetParent(hwnd) != nullptr || IsExcludedWindowClass(hwnd)) {
        return TRUE;
    }

    if (IsHidden(hwnd)) {
        windows->push_back(hwnd);
        return TRUE;
    }

    if (!IsPinned(hwnd) || !IsWindowVisible(hwnd) || GetSystemMenu(hwnd, FALSE) == nullptr) {
        return TRUE;
    }

    wchar_t title[256] = {};
    if (GetWindowTextW(hwnd, title, static_cast<int>(std::size(title))) == 0) {
        return TRUE;
    }

    windows->push_back(hwnd);
    return TRUE;
}

void PopulateManageList(HWND dialog)
{
    HWND listView = GetDlgItem(dialog, IDC_MANAGE_LIST);
    ListView_DeleteAllItems(listView);

    std::vector<HWND> windows;
    EnumWindows(CollectManagedWindowsProc, reinterpret_cast<LPARAM>(&windows));

    int index = 0;
    for (HWND hwnd : windows) {
        wchar_t title[256] = {};
        GetWindowTextW(hwnd, title, static_cast<int>(std::size(title)));

        LVITEMW item = {};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = index;
        item.pszText = title;
        item.lParam = reinterpret_cast<LPARAM>(hwnd);
        const int insertedIndex = ListView_InsertItem(listView, &item);
        if (insertedIndex < 0) {
            continue;
        }

        std::wstring state = BuildStateText(IsPinned(hwnd), IsHidden(hwnd), IsHiddenInTray(hwnd));
        ListView_SetItemText(listView, insertedIndex, 1, state.data());
        ++index;
    }
}

[[nodiscard]] std::wstring GetWindowProcessPath(HWND hwnd)
{
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (process == nullptr) {
        return {};
    }

    std::wstring path(1024, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    const bool ok = QueryFullProcessImageNameW(process, 0, path.data(), &size) != FALSE;
    CloseHandle(process);
    if (!ok) {
        return {};
    }

    path.resize(size);
    return path;
}

// The executable's FileDescription (e.g. "Brave Browser"), falling back to its
// file name without extension.
[[nodiscard]] std::wstring GetProcessDisplayName(const std::wstring& processPath)
{
    if (processPath.empty()) {
        return {};
    }

    DWORD ignored = 0;
    const DWORD infoSize = GetFileVersionInfoSizeW(processPath.c_str(), &ignored);
    if (infoSize > 0) {
        std::vector<BYTE> info(infoSize);
        if (GetFileVersionInfoW(processPath.c_str(), 0, infoSize, info.data())) {
            struct LanguageCodePage {
                WORD language;
                WORD codePage;
            };
            LanguageCodePage* translations = nullptr;
            UINT translationsSize = 0;
            if (VerQueryValueW(
                    info.data(),
                    L"\\VarFileInfo\\Translation",
                    reinterpret_cast<void**>(&translations),
                    &translationsSize) &&
                translationsSize >= sizeof(LanguageCodePage)) {
                wchar_t subBlock[64] = {};
                swprintf_s(
                    subBlock,
                    L"\\StringFileInfo\\%04x%04x\\FileDescription",
                    translations[0].language,
                    translations[0].codePage);

                wchar_t* description = nullptr;
                UINT descriptionLength = 0;
                if (VerQueryValueW(
                        info.data(),
                        subBlock,
                        reinterpret_cast<void**>(&description),
                        &descriptionLength) &&
                    descriptionLength > 1 && description[0] != L'\0') {
                    return description;
                }
            }
        }
    }

    std::wstring name = processPath;
    const auto slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        name.erase(0, slash + 1);
    }
    const auto dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos) {
        name.erase(dot);
    }
    return name;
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

// Makes the per-window tray icons match the set of windows currently hidden in
// the tray by us: adds icons for newly hidden windows and drops icons for ones
// that were restored, shown again by their own app, or destroyed.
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

    // Only poll while there is something to keep in sync; the hook DLL's
    // notification restarts it when a window is next hidden in the tray.
    if (g_hiddenTrayIcons.empty()) {
        KillTimer(g_hostWindow, kHiddenTraySyncTimerId);
    } else {
        SetTimer(g_hostWindow, kHiddenTraySyncTimerId, kHiddenTraySyncIntervalMs, nullptr);
    }
}

void UnhideWindow(HWND hwnd)
{
    ShowWindow(hwnd, SW_SHOW);
    RemovePropW(hwnd, kHiddenProp);
    RemovePropW(hwnd, kHiddenInTrayProp);
}

void RestoreWindow(HWND hwnd)
{
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return;
    }

    if (IsPinned(hwnd)) {
        SetWindowPos(
            hwnd,
            HWND_NOTOPMOST,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    if (IsHidden(hwnd)) {
        UnhideWindow(hwnd);
    }
}

void RestoreSelectedWindows(HWND dialog)
{
    HWND listView = GetDlgItem(dialog, IDC_MANAGE_LIST);

    int index = -1;
    while ((index = ListView_GetNextItem(listView, index, LVNI_SELECTED)) != -1) {
        LVITEMW item = {};
        item.mask = LVIF_PARAM;
        item.iItem = index;
        ListView_GetItem(listView, &item);
        RestoreWindow(reinterpret_cast<HWND>(item.lParam));
    }

    SyncHiddenTrayIcons();
    PopulateManageList(dialog);
}

void RestoreAllWindows(HWND dialog)
{
    HWND listView = GetDlgItem(dialog, IDC_MANAGE_LIST);
    const int count = ListView_GetItemCount(listView);

    for (int index = 0; index < count; ++index) {
        LVITEMW item = {};
        item.mask = LVIF_PARAM;
        item.iItem = index;
        ListView_GetItem(listView, &item);
        RestoreWindow(reinterpret_cast<HWND>(item.lParam));
    }

    SyncHiddenTrayIcons();
    PopulateManageList(dialog);
}

void SetUpManageListColumns(HWND dialog)
{
    HWND listView = GetDlgItem(dialog, IDC_MANAGE_LIST);
    ListView_SetExtendedListViewStyle(listView, LVS_EX_FULLROWSELECT);

    LVCOLUMNW column = {};
    column.mask = LVCF_TEXT | LVCF_WIDTH;

    column.pszText = const_cast<LPWSTR>(L"Window");
    column.cx = 180;
    ListView_InsertColumn(listView, 0, &column);

    column.pszText = const_cast<LPWSTR>(L"State");
    column.cx = 90;
    ListView_InsertColumn(listView, 1, &column);
}

INT_PTR CALLBACK ManageDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_INITDIALOG: {
        const bool dark = IsSystemDarkModeEnabled();
        SetWindowLongPtrW(dialog, GWLP_USERDATA, dark ? 1 : 0);
        ApplyDarkTitleBar(dialog, dark);

        SetWindowPos(
            dialog,
            HWND_TOPMOST,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetUpManageListColumns(dialog);
        ApplyDarkListView(GetDlgItem(dialog, IDC_MANAGE_LIST), dark);
        PopulateManageList(dialog);
        return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
        return HandleDarkDialogColor(
            GetWindowLongPtrW(dialog, GWLP_USERDATA) != 0,
            reinterpret_cast<HDC>(wParam));

    case WM_DRAWITEM: {
        auto* drawItem = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (drawItem != nullptr && drawItem->CtlType == ODT_BUTTON) {
            DrawOwnerButton(*drawItem, GetWindowLongPtrW(dialog, GWLP_USERDATA) != 0);
            return TRUE;
        }
        break;
    }

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_MANAGE_RESTORE_SELECTED:
            RestoreSelectedWindows(dialog);
            return TRUE;
        case IDC_MANAGE_RESTORE_ALL:
            RestoreAllWindows(dialog);
            return TRUE;
        case IDC_MANAGE_REFRESH:
            PopulateManageList(dialog);
            return TRUE;
        case IDOK:
        case IDCANCEL:
            EndDialog(dialog, IDOK);
            return TRUE;
        default:
            break;
        }
        break;

    default:
        break;
    }

    return FALSE;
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
    const std::wstring& newDllPath)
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
        if (LoadHookModule()) {
            g_startHooks();
        }

        ShowBalloonNotification(
            L"AlwaysOnTop update failed",
            L"Couldn't install the update - still running the current version. "
            L"It will try again at the next check.");
        return;
    }

    std::wstring commandLine = L"\"" + exePath + L"\"";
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
            MessageBoxW(
                g_hostWindow,
                L"Couldn't restart AlwaysOnTop as administrator.",
                L"AlwaysOnTop",
                MB_ICONWARNING | MB_OK);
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
            MessageBoxW(g_hostWindow, result.message.c_str(), L"AlwaysOnTop", MB_ICONWARNING | MB_OK);
        }
        return;
    }

    if (result.upToDate) {
        if (result.manual) {
            const std::wstring text = L"You're on the latest version (" + result.version + L").";
            MessageBoxW(g_hostWindow, text.c_str(), L"AlwaysOnTop", MB_ICONINFORMATION | MB_OK);
        }
        return;
    }

    if (result.readyToInstall) {
        const std::wstring directory = GetExecutableDirectory();
        const std::wstring newDllPath = directory + L"\\" + kHookDllPrefix + L"-" +
            StripVersionTagPrefix(result.version) + L".dll";

        ShowBalloonNotification(
            L"AlwaysOnTop is updating",
            L"Installing version " + result.version + L" - the app will restart automatically.");
        ApplyStagedUpdate(result.stagedExePath, result.stagedDllPath, newDllPath);
    }
}

void ShowTrayMenu()
{
    POINT cursor = {};
    GetCursorPos(&cursor);

    SetForegroundWindow(g_hostWindow);
    TrackPopupMenu(
        g_trayMenu,
        TPM_RIGHTALIGN | TPM_BOTTOMALIGN,
        cursor.x,
        cursor.y,
        0,
        g_hostWindow,
        nullptr);
    PostMessageW(g_hostWindow, WM_NULL, 0, 0);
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
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    AppendMenuW(menu, MF_STRING, kRestoreHiddenMenuId, L"&Restore Window");
    AppendMenuW(menu, MF_STRING, kManageMenuId, kManageMenuText);
    SetMenuDefaultItem(menu, kRestoreHiddenMenuId, FALSE);

    POINT cursor = {};
    GetCursorPos(&cursor);

    SetForegroundWindow(g_hostWindow);
    const UINT command = static_cast<UINT>(TrackPopupMenu(
        menu,
        TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
        cursor.x,
        cursor.y,
        0,
        g_hostWindow,
        nullptr));
    PostMessageW(g_hostWindow, WM_NULL, 0, 0);
    DestroyMenu(menu);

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

LRESULT CALLBACK HostWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    // Registered messages have runtime ids, so they can't be switch cases.
    if (message != 0 && message == g_hiddenStateChangedMessage) {
        SyncHiddenTrayIcons();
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

    case kUpdateResultMessage: {
        std::unique_ptr<UpdateResult> result(reinterpret_cast<UpdateResult*>(lParam));
        if (result != nullptr) {
            HandleUpdateResult(*result);
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == kUpdateCheckTimerId) {
            CheckForUpdatesAsync(hwnd, false);
        } else if (wParam == kHiddenTraySyncTimerId) {
            SyncHiddenTrayIcons();
        }
        return 0;

    case WM_MEASUREITEM: {
        auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (measure != nullptr && measure->CtlType == ODT_MENU) {
            measure->itemWidth = 180;
            measure->itemHeight = kMenuItemHeight;
            return TRUE;
        }
        break;
    }

    case WM_DRAWITEM: {
        auto* drawItem = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (drawItem != nullptr && drawItem->CtlType == ODT_MENU) {
            switch (drawItem->itemID) {
            case kManageMenuId:
                DrawMenuIconAndText(*drawItem, g_manageIcon, kManageMenuText);
                return TRUE;
            case kCheckUpdatesMenuId:
                DrawMenuIconAndText(*drawItem, g_updateIcon, kCheckUpdatesMenuText);
                return TRUE;
            case kRestartElevatedMenuId:
                DrawMenuIconAndText(*drawItem, g_shieldIcon, kRestartElevatedMenuText);
                return TRUE;
            case kAboutMenuId:
                DrawMenuIconAndText(*drawItem, g_appIcon, kAboutMenuText);
                return TRUE;
            case kQuitMenuId:
                DrawMenuIconAndText(*drawItem, g_quitIcon, kQuitMenuText);
                return TRUE;
            default:
                break;
            }
        }
        break;
    }

    case WM_DESTROY:
        KillTimer(hwnd, kUpdateCheckTimerId);
        KillTimer(hwnd, kHiddenTraySyncTimerId);
        RemoveAllHiddenTrayIcons();
        RemoveTrayIcon();
        if (g_trayMenu != nullptr) {
            DestroyMenu(g_trayMenu);
            g_trayMenu = nullptr;
        }
        if (g_appIcon != nullptr) {
            DestroyIcon(g_appIcon);
            g_appIcon = nullptr;
        }
        if (g_quitIcon != nullptr) {
            DestroyIcon(g_quitIcon);
            g_quitIcon = nullptr;
        }
        if (g_manageIcon != nullptr) {
            DestroyIcon(g_manageIcon);
            g_manageIcon = nullptr;
        }
        if (g_updateIcon != nullptr) {
            DestroyIcon(g_updateIcon);
            g_updateIcon = nullptr;
        }
        if (g_shieldIcon != nullptr) {
            DestroyIcon(g_shieldIcon);
            g_shieldIcon = nullptr;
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
    g_appIcon = LoadIconW(g_instance, MAKEINTRESOURCEW(IDI_APP_ICON));
    if (g_appIcon == nullptr) {
        g_appIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }
    g_quitIcon = CreateQuitIcon(kMenuIconSize);
    g_manageIcon = CreateManageIcon(kMenuIconSize);
    g_updateIcon = CreateUpdateIcon(kMenuIconSize);
    const bool elevated = IsProcessElevated();
    if (!elevated) {
        g_shieldIcon = LoadShieldIcon();
    }

    g_trayMenu = CreatePopupMenu();
    if (g_trayMenu == nullptr) {
        return false;
    }

    AppendMenuW(g_trayMenu, MF_OWNERDRAW, kManageMenuId, nullptr);
    AppendMenuW(g_trayMenu, MF_SEPARATOR, 0, nullptr);
    // Pointless once elevated, and there's no going back down from here.
    if (!elevated) {
        AppendMenuW(g_trayMenu, MF_OWNERDRAW, kRestartElevatedMenuId, nullptr);
    }
    AppendMenuW(g_trayMenu, MF_OWNERDRAW, kCheckUpdatesMenuId, nullptr);
    AppendMenuW(g_trayMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(g_trayMenu, MF_OWNERDRAW, kAboutMenuId, nullptr);
    AppendMenuW(g_trayMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(g_trayMenu, MF_OWNERDRAW, kQuitMenuId, nullptr);

    g_trayIcon = {};
    g_trayIcon.cbSize = sizeof(g_trayIcon);
    g_trayIcon.hWnd = g_hostWindow;
    g_trayIcon.uID = kMainTrayIconId;
    g_trayIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_trayIcon.uCallbackMessage = kTrayCallbackMessage;
    g_trayIcon.hIcon = g_appIcon;
    wcscpy_s(
        g_trayIcon.szTip,
        elevated ? L"AlwaysOnTop (Administrator) - right-click title bars to pin or hide windows"
                 : L"AlwaysOnTop - right-click title bars to pin or hide windows");

    return Shell_NotifyIconW(NIM_ADD, &g_trayIcon) != FALSE;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    g_instance = instance;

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
        MessageBoxW(
            nullptr,
            L"AlwaysOnTop is already running.",
            L"AlwaysOnTop",
            MB_ICONINFORMATION | MB_OK);
        return 0;
    }

    INITCOMMONCONTROLSEX commonControls = {};
    commonControls.dwSize = sizeof(commonControls);
    commonControls.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&commonControls);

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

    CleanupStaleHookDlls();

    // The hook DLL posts from inside other processes, some possibly at a
    // lower integrity level, so let its notification through UIPI;
    // TaskbarCreated likewise needs letting through when we run elevated.
    g_hiddenStateChangedMessage = RegisterWindowMessageW(kHiddenStateChangedMessageName);
    g_taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
    ChangeWindowMessageFilterEx(g_hostWindow, g_hiddenStateChangedMessage, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_hostWindow, g_taskbarCreatedMessage, MSGFLT_ALLOW, nullptr);

    // Also picks up windows a previous instance left hidden (e.g. across a
    // self-update).
    SyncHiddenTrayIcons();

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