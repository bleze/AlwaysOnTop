#include "AlwaysOnTop/GlyphBitmap.h"
#include "AlwaysOnTop/Shared.h"

#include <string>
#include <vector>

namespace {

HINSTANCE g_instance = nullptr;
HHOOK g_shellHook = nullptr;
HHOOK g_getMessageHook = nullptr;
HHOOK g_callWndProcRetHook = nullptr;
HHOOK g_cbtHook = nullptr;

[[nodiscard]] HWND ResolveRootWindow(HWND hwnd)
{
    if (hwnd == nullptr) {
        return nullptr;
    }

    const HWND root = GetAncestor(hwnd, GA_ROOT);
    return root != nullptr ? root : hwnd;
}

[[nodiscard]] bool IsTopLevelWindow(HWND hwnd)
{
    return GetParent(hwnd) == nullptr;
}

[[nodiscard]] bool ShouldProcessWindow(HWND hwnd)
{
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return false;
    }

    if (!IsWindowVisible(hwnd) || !IsTopLevelWindow(hwnd)) {
        return false;
    }

    wchar_t className[64] = {};
    if (GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) == 0) {
        return false;
    }

    if (wcscmp(className, L"Shell_TrayWnd") == 0 ||
        wcscmp(className, L"Progman") == 0 ||
        wcscmp(className, L"WorkerW") == 0) {
        return false;
    }

    return GetSystemMenu(hwnd, FALSE) != nullptr;
}

[[nodiscard]] bool IsAlwaysOnTop(HWND hwnd)
{
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

void PostToHost(const wchar_t* messageName)
{
    HWND host = FindWindowW(kHostWindowClassName, nullptr);
    const UINT message = RegisterWindowMessageW(messageName);
    if (host != nullptr && message != 0) {
        PostMessageW(host, message, 0, 0);
    }
}

void ToggleAlwaysOnTop(HWND hwnd)
{
    const bool currentlyOnTop = IsAlwaysOnTop(hwnd);
    if (currentlyOnTop) {
        RemovePropW(hwnd, kPinnedProp);
    } else {
        SetPropW(hwnd, kPinnedProp, reinterpret_cast<HANDLE>(1));
    }
    SetWindowPos(
        hwnd,
        currentlyOnTop ? HWND_NOTOPMOST : HWND_TOPMOST,
        0,
        0,
        0,
        0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    PostToHost(kHiddenStateChangedMessageName);
}

// Shared by Segoe Fluent Icons (Windows 11) and Segoe MDL2 Assets (Windows 10).
constexpr wchar_t kPinGlyph = 0xE718;
constexpr wchar_t kHideGlyph = 0xED1A;
constexpr wchar_t kHideInTrayGlyph = 0xE896;
constexpr wchar_t kManageWindowsGlyph = 0xE7C4;
// Close to the visual size of Windows' own Restore/Minimize/Close icons.
constexpr int kMenuGlyphSize = 12;
// Rows are as tall as their bitmap needs, so this is what makes ours line up
// with the ones around them.
constexpr int kMenuBitmapHeight = 16;

struct MenuGlyph {
    wchar_t glyph;
    UINT dpi;
    COLORREF color;
    HBITMAP bitmap;
};

// Menus only borrow their bitmaps, so each process keeps the few it needs
// until the DLL is unloaded. Hooks run on any of the process's UI threads.
SRWLOCK g_menuGlyphsLock = SRWLOCK_INIT;
std::vector<MenuGlyph> g_menuGlyphs;

[[nodiscard]] HBITMAP GetMenuGlyph(wchar_t glyph, UINT dpi, COLORREF color)
{
    AcquireSRWLockExclusive(&g_menuGlyphsLock);
    HBITMAP bitmap = nullptr;
    for (const MenuGlyph& known : g_menuGlyphs) {
        if (known.glyph == glyph && known.dpi == dpi && known.color == color) {
            bitmap = known.bitmap;
            break;
        }
    }
    if (bitmap == nullptr) {
        const auto scale = [dpi](int size) { return MulDiv(size, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI); };
        bitmap = CreateGlyphBitmap(glyph, scale(kMenuGlyphSize), scale(kMenuBitmapHeight), color);
        if (bitmap != nullptr) {
            g_menuGlyphs.push_back({glyph, dpi, color, bitmap});
        }
    }
    ReleaseSRWLockExclusive(&g_menuGlyphsLock);
    return bitmap;
}

// Whether this process's menus are dark, which takes both the system setting
// and the app having opted in. Only uxtheme knows, through exports that have
// no names and exist from Windows 10 1809.
[[nodiscard]] bool AreMenusDark()
{
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto getVersion =
        reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW version = {};
    version.dwOSVersionInfoSize = sizeof(version);
    if (getVersion == nullptr || getVersion(&version) != 0 || version.dwBuildNumber < 17763) {
        return false;
    }

    HIGHCONTRASTW highContrast = {};
    highContrast.cbSize = sizeof(highContrast);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(highContrast), &highContrast, 0) &&
        (highContrast.dwFlags & HCF_HIGHCONTRASTON) != 0) {
        return false;
    }

    // Not loaded means this process has no themed menus at all.
    const HMODULE uxtheme = GetModuleHandleW(L"uxtheme.dll");
    if (uxtheme == nullptr) {
        return false;
    }
    using QueryFn = bool(WINAPI*)();
    const auto shouldAppsUseDarkMode = reinterpret_cast<QueryFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(132)));
    const auto isDarkModeAllowedForApp = reinterpret_cast<QueryFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(139)));
    return shouldAppsUseDarkMode != nullptr && isDarkModeAllowedForApp != nullptr && shouldAppsUseDarkMode() &&
        isDarkModeAllowedForApp();
}

// System menus show either the check mark or the bitmap, so a pinned window
// gets its check mark in place of the pin.
void SetMenuGlyphs(HWND hwnd, HMENU menu)
{
    const UINT dpi = GetDpiForWindow(hwnd);
    const COLORREF color = AreMenusDark() ? RGB(255, 255, 255) : GetSysColor(COLOR_MENUTEXT);

    const auto set = [&](UINT command, wchar_t glyph) {
        MENUITEMINFOW info = {};
        info.cbSize = sizeof(info);
        info.fMask = MIIM_BITMAP;
        info.hbmpItem = GetMenuGlyph(glyph, dpi, color);
        if (info.hbmpItem != nullptr) {
            SetMenuItemInfoW(menu, command, FALSE, &info);
        }
    };
    set(kAlwaysOnTopCommandId, kPinGlyph);
    set(kHideWindowCommandId, kHideGlyph);
    set(kHideInTrayCommandId, kHideInTrayGlyph);
    set(kManageWindowsCommandId, kManageWindowsGlyph);
}

void UpdateMenuCheckState(HWND hwnd, HMENU menu)
{
    const UINT checkFlags = IsAlwaysOnTop(hwnd) ? MF_CHECKED : MF_UNCHECKED;
    CheckMenuItem(menu, kAlwaysOnTopCommandId, MF_BYCOMMAND | checkFlags);
}

void ShowManageWindow()
{
    // The user is in this process right now, so only it can let the host bring
    // its window to the front.
    DWORD hostProcessId = 0;
    if (GetWindowThreadProcessId(FindWindowW(kHostWindowClassName, nullptr), &hostProcessId) != 0) {
        AllowSetForegroundWindow(hostProcessId);
    }
    PostToHost(kShowManageWindowMessageName);
}

void HideWindow(HWND hwnd, bool inTray)
{
    ShowWindow(hwnd, SW_HIDE);
    SetPropW(hwnd, kHiddenProp, reinterpret_cast<HANDLE>(1));
    if (inTray) {
        SetPropW(hwnd, kHiddenInTrayProp, reinterpret_cast<HANDLE>(1));
    } else {
        RemovePropW(hwnd, kHiddenInTrayProp);
    }

    // Let the host know so it can add (or drop) a tray icon for the window.
    PostToHost(kHiddenStateChangedMessageName);
}

// Window property marking that we added the separator immediately before our
// own items ourselves, rather than reusing one the host already had there.
constexpr const wchar_t* kOwnsLeadingSeparatorProp = L"AlwaysOnTop.OwnsLeadingSeparator";

// Removes our items and the trailing separator we always add right after it
// (always safe to remove - nothing else could have put a separator there).
// The leading separator is only removed if kOwnsLeadingSeparatorProp says we
// added it ourselves last time; if we instead reused one the host already
// had, it's left untouched, so we never permanently delete something the
// host still relies on once our own items are gone. Safe to call when our
// items are absent.
void StripAlwaysOnTopItems(HWND hwnd, HMENU menu)
{
    // Trailing separator first, by position relative to our last item, before
    // anything else shifts indices around. Versions before 0.9.0 left menus
    // behind that end with Hide in Tray.
    const UINT lastId = GetMenuState(menu, kManageWindowsCommandId, MF_BYCOMMAND) != static_cast<UINT>(-1)
        ? kManageWindowsCommandId
        : kHideInTrayCommandId;
    for (int i = 0, count = GetMenuItemCount(menu); i < count; ++i) {
        if (GetMenuItemID(menu, i) == lastId) {
            if (i + 1 < count) {
                const UINT nextState = GetMenuState(menu, i + 1, MF_BYPOSITION);
                if (nextState != static_cast<UINT>(-1) && (nextState & MF_SEPARATOR) != 0) {
                    RemoveMenu(menu, i + 1, MF_BYPOSITION);
                }
            }
            break;
        }
    }

    // Our first item is Always on Top, or Hide Window where we leave Always on
    // Top out (see IsTaskManagerWindow).
    if (GetPropW(hwnd, kOwnsLeadingSeparatorProp) != nullptr) {
        for (int i = 0, count = GetMenuItemCount(menu); i < count; ++i) {
            const UINT id = GetMenuItemID(menu, i);
            if (id == kAlwaysOnTopCommandId || id == kHideWindowCommandId) {
                if (i > 0) {
                    const UINT prevState = GetMenuState(menu, i - 1, MF_BYPOSITION);
                    if (prevState != static_cast<UINT>(-1) && (prevState & MF_SEPARATOR) != 0) {
                        RemoveMenu(menu, i - 1, MF_BYPOSITION);
                    }
                }
                break;
            }
        }
    }

    RemoveMenu(menu, kAlwaysOnTopCommandId, MF_BYCOMMAND);
    RemoveMenu(menu, kHideWindowCommandId, MF_BYCOMMAND);
    RemoveMenu(menu, kHideInTrayCommandId, MF_BYCOMMAND);
    RemoveMenu(menu, kManageWindowsCommandId, MF_BYCOMMAND);
}

void EnsureAlwaysOnTopMenu(HWND hwnd)
{
    if (!ShouldProcessWindow(hwnd)) {
        return;
    }

    HMENU menu = GetSystemMenu(hwnd, FALSE);
    if (menu == nullptr) {
        return;
    }

    // The menu itself is the source of truth: some hosts (Chromium-based apps
    // in particular) rebuild their native system menu between opens, silently
    // dropping our items or splicing their own in between ours. Captured logs
    // show Brave's rebuild always inserts its dynamic block at "one position
    // before whatever item is currently last" - so appending our pair at the
    // true end (making one of them the last item) guarantees Brave's next
    // rebuild lands its insert *inside* our pair, no matter how we time our
    // own fix-up relative to that rebuild. Inserting our pair immediately
    // before whatever the host's own last item is (e.g. "Close") instead
    // keeps that item last, so Brave's insert keeps landing before it - a
    // slot that was never ours to begin with.
    StripAlwaysOnTopItems(hwnd, menu);

    const int count = GetMenuItemCount(menu);
    int insertPos = count > 0 ? count - 1 : 0;

    // If the host already has a separator right where we're about to land,
    // reuse it rather than stacking a second one - but leave it in place
    // rather than deleting and replacing it: it may be one the host still
    // relies on once our own items are gone again (e.g. the separator
    // before "Close"), so only a separator we actually add ourselves is
    // ever safe to remove later. Track which case this was via a window
    // property so StripAlwaysOnTopItems knows whether it's safe to remove.
    const bool hostAlreadyHasSeparator =
        insertPos > 0 && (GetMenuState(menu, insertPos - 1, MF_BYPOSITION) & MF_SEPARATOR) != 0;
    if (hostAlreadyHasSeparator) {
        RemovePropW(hwnd, kOwnsLeadingSeparatorProp);
    } else {
        InsertMenuW(menu, insertPos, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
        ++insertPos;
        SetPropW(hwnd, kOwnsLeadingSeparatorProp, reinterpret_cast<HANDLE>(1));
    }

    if (!IsTaskManagerWindow(hwnd)) {
        InsertMenuW(
            menu,
            insertPos,
            MF_BYPOSITION | MF_STRING,
            kAlwaysOnTopCommandId,
            L"&Always on Top");
        ++insertPos;
    }
    InsertMenuW(
        menu,
        insertPos,
        MF_BYPOSITION | MF_STRING,
        kHideWindowCommandId,
        L"Hide &Window");
    InsertMenuW(
        menu,
        insertPos + 1,
        MF_BYPOSITION | MF_STRING,
        kHideInTrayCommandId,
        L"Hide in &Tray");
    InsertMenuW(
        menu,
        insertPos + 2,
        MF_BYPOSITION | MF_STRING,
        kManageWindowsCommandId,
        L"Mana&ge Windows...");
    InsertMenuW(menu, insertPos + 3, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);

    SetMenuGlyphs(hwnd, menu);
    UpdateMenuCheckState(hwnd, menu);
}

void RefreshSystemMenu(HWND hwnd, HMENU menu)
{
    hwnd = ResolveRootWindow(hwnd);
    if (hwnd == nullptr) {
        return;
    }

    HMENU systemMenu = GetSystemMenu(hwnd, FALSE);
    if (systemMenu == nullptr || menu != systemMenu) {
        return;
    }

    EnsureAlwaysOnTopMenu(hwnd);
}

// The window around a Store app (Clock, Calculator, ...), which belongs to
// ApplicationFrameHost.exe rather than to the app itself.
[[nodiscard]] bool IsStoreAppFrame(HWND hwnd)
{
    wchar_t className[32] = {};
    return GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) != 0 &&
        wcscmp(className, L"ApplicationFrameWindow") == 0;
}

BOOL CALLBACK PrepareStoreAppFrameProc(HWND hwnd, LPARAM)
{
    if (IsStoreAppFrame(hwnd)) {
        EnsureAlwaysOnTopMenu(hwnd);
    }
    return TRUE;
}

// Hooks can be called outside the process they concern when its bitness
// differs from ours. The other build of this DLL handles those windows.
[[nodiscard]] bool IsOnCurrentThread(HWND hwnd)
{
    return GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId();
}

// Returns false if the command isn't one of ours.
bool HandleSystemCommand(HWND hwnd, WPARAM wParam)
{
    switch (wParam & 0xFFF0) {
    case kAlwaysOnTopCommandId: {
        ToggleAlwaysOnTop(hwnd);
        HMENU menu = GetSystemMenu(hwnd, FALSE);
        if (menu != nullptr) {
            UpdateMenuCheckState(hwnd, menu);
        }
        return true;
    }
    case kHideWindowCommandId:
        HideWindow(hwnd, false);
        return true;
    case kHideInTrayCommandId:
        HideWindow(hwnd, true);
        return true;
    case kManageWindowsCommandId:
        ShowManageWindow();
        return true;
    default:
        return false;
    }
}

// Store app frames open their system menu without any WM_INITMENUPOPUP, so for
// those we add our items when the menu's own window is created, which is before
// it's measured. That window has no owner yet, hence going by thread.
LRESULT CALLBACK CbtHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HCBT_CREATEWND) {
        const HWND hwnd = reinterpret_cast<HWND>(wParam);
        wchar_t className[16] = {};
        if (IsOnCurrentThread(hwnd) &&
            GetClassNameW(hwnd, className, static_cast<int>(std::size(className))) != 0 &&
            wcscmp(className, L"#32768") == 0) {
            EnumThreadWindows(GetCurrentThreadId(), PrepareStoreAppFrameProc, 0);
        }
    }

    return CallNextHookEx(g_cbtHook, code, wParam, lParam);
}

LRESULT CALLBACK ShellHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code >= 0) {
        if (code == HSHELL_WINDOWDESTROYED) {
            RemovePropW(reinterpret_cast<HWND>(wParam), kHiddenProp);
            RemovePropW(reinterpret_cast<HWND>(wParam), kHiddenInTrayProp);
            RemovePropW(reinterpret_cast<HWND>(wParam), kBossHiddenProp);
            RemovePropW(reinterpret_cast<HWND>(wParam), kPinnedProp);
            RemovePropW(reinterpret_cast<HWND>(wParam), kAutoPinnedProp);
            RemovePropW(reinterpret_cast<HWND>(wParam), kOpacityProp);
            RemovePropW(reinterpret_cast<HWND>(wParam), kOwnsLeadingSeparatorProp);
        }
    }

    return CallNextHookEx(g_shellHook, code, wParam, lParam);
}

LRESULT CALLBACK CallWndProcRetHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code >= 0) {
        const auto* callInfo = reinterpret_cast<CWPRETSTRUCT*>(lParam);

        // WM_INITMENUPOPUP is sent after WM_INITMENU, right before the popup is
        // actually shown - the last point in the sequence, and (per observed
        // Chromium behavior) where hosts like Brave do their own dynamic-item
        // rebuild (e.g. "Reopen closed tab"), not in WM_INITMENU. Reacting
        // here, via WH_CALLWNDPROCRET (fires after the target wndproc has
        // already handled the message), means the host has always finished its
        // own rebuild by the time we touch the menu, so we're never the one
        // racing it into duplicating its own items.
        //
        // MSDN documents HIWORD(lParam) as nonzero specifically for the
        // window/system menu, but captured logs show Brave's real system-menu
        // popup reports HIWORD == 0 - its custom title bar likely drives
        // TrackPopupMenu itself rather than going through the normal
        // SC_MOUSEMENU path Windows expects that flag to reflect. Skip the
        // flag entirely and let RefreshSystemMenu's own identity check (is
        // this popup literally GetSystemMenu(hwnd, FALSE)?) decide instead -
        // that's accurate regardless of how the host triggered the popup, and
        // it also means we re-fix on every open rather than only once at
        // window creation, so we keep catching up with any later rebuild.
        if (callInfo != nullptr && callInfo->message == WM_INITMENUPOPUP && IsOnCurrentThread(callInfo->hwnd)) {
            RefreshSystemMenu(
                callInfo->hwnd,
                reinterpret_cast<HMENU>(callInfo->wParam));
        } else if (
            // Some apps send the chosen command instead of posting it, so
            // GetMessageHookProc never sees it: Store app frames, and Chromium
            // when its menu was opened with the mouse. Posted commands never
            // get here, so nothing is handled twice.
            callInfo != nullptr && callInfo->message == WM_SYSCOMMAND && IsOnCurrentThread(callInfo->hwnd)) {
            HandleSystemCommand(ResolveRootWindow(callInfo->hwnd), callInfo->wParam);
        }
    }

    return CallNextHookEx(g_callWndProcRetHook, code, wParam, lParam);
}

// Whether a message is about to open a system menu, or may be.
[[nodiscard]] bool MayOpenSystemMenu(UINT message)
{
    constexpr UINT kTaskbarMenuMessage = 0x0313; // Undocumented, from the taskbar.
    return message == WM_NCRBUTTONDOWN || message == WM_NCRBUTTONUP || message == WM_NCLBUTTONDOWN ||
        message == WM_SYSKEYDOWN || message == WM_SYSCOMMAND || message == kTaskbarMenuMessage;
}

LRESULT CALLBACK GetMessageHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code >= 0 && wParam == PM_REMOVE) {
        auto* message = reinterpret_cast<MSG*>(lParam);
        if (message == nullptr) {
            return CallNextHookEx(g_getMessageHook, code, wParam, lParam);
        }

        // Windows share one system menu until someone asks for theirs, which
        // gives them their own copy. That has to happen before the menu opens,
        // or it would open without our items the first time. Adding those has
        // to wait, though (see Aot_Start).
        if (MayOpenSystemMenu(message->message) && IsOnCurrentThread(message->hwnd)) {
            GetSystemMenu(ResolveRootWindow(message->hwnd), FALSE);
        }

        if (message->message == WM_SYSCOMMAND && IsOnCurrentThread(message->hwnd) &&
            HandleSystemCommand(ResolveRootWindow(message->hwnd), message->wParam)) {
            message->message = WM_NULL;
        }
    }

    return CallNextHookEx(g_getMessageHook, code, wParam, lParam);
}

void RemoveAlwaysOnTopMenu(HWND hwnd)
{
    HMENU menu = GetSystemMenu(hwnd, FALSE);
    if (menu == nullptr) {
        return;
    }

    StripAlwaysOnTopItems(hwnd, menu);
    RemovePropW(hwnd, kOwnsLeadingSeparatorProp);
}

void RestoreHiddenWindow(HWND hwnd)
{
    if (GetPropW(hwnd, kHiddenProp) != nullptr) {
        ShowWindow(hwnd, SW_SHOW);
        RemovePropW(hwnd, kHiddenProp);
        RemovePropW(hwnd, kHiddenInTrayProp);
        RemovePropW(hwnd, kBossHiddenProp);
    }
}

BOOL CALLBACK CleanupWindowsProc(HWND hwnd, LPARAM)
{
    RemoveAlwaysOnTopMenu(hwnd);
    RestoreHiddenWindow(hwnd);
    return TRUE;
}

} // namespace

extern "C" __declspec(dllexport) bool Aot_Start()
{
    if (g_instance == nullptr) {
        return false;
    }

    if (g_shellHook == nullptr) {
        g_shellHook = SetWindowsHookExW(WH_SHELL, ShellHookProc, g_instance, 0);
    }

    if (g_callWndProcRetHook == nullptr) {
        g_callWndProcRetHook =
            SetWindowsHookExW(WH_CALLWNDPROCRET, CallWndProcRetHookProc, g_instance, 0);
    }

    if (g_getMessageHook == nullptr) {
        g_getMessageHook = SetWindowsHookExW(WH_GETMESSAGE, GetMessageHookProc, g_instance, 0);
    }

    if (g_cbtHook == nullptr) {
        g_cbtHook = SetWindowsHookExW(WH_CBT, CbtHookProc, g_instance, 0);
    }

    // Deliberately not populated eagerly here (or on window creation): for
    // Chromium hosts, doing so before the user has ever opened the menu
    // races their own lazy-built dynamic content (e.g. Brave's "Reopen closed
    // tab" section), which doesn't exist yet at this point. Our insert then
    // consumes the plain window's still-generic trailing separator for its
    // own boundary, leaving nothing where the host's own content later
    // expects one already there. EnsureAlwaysOnTopMenu only ever runs from
    // WM_INITMENUPOPUP (see RefreshSystemMenu), by which point the host has
    // always finished building whatever it's going to build for this open, or
    // for Store app frames from CbtHookProc.
    return g_shellHook != nullptr &&
           g_callWndProcRetHook != nullptr &&
           g_getMessageHook != nullptr &&
           g_cbtHook != nullptr;
}

extern "C" __declspec(dllexport) void Aot_Unhook()
{
    if (g_shellHook != nullptr) {
        UnhookWindowsHookEx(g_shellHook);
        g_shellHook = nullptr;
    }

    if (g_callWndProcRetHook != nullptr) {
        UnhookWindowsHookEx(g_callWndProcRetHook);
        g_callWndProcRetHook = nullptr;
    }

    if (g_getMessageHook != nullptr) {
        UnhookWindowsHookEx(g_getMessageHook);
        g_getMessageHook = nullptr;
    }

    if (g_cbtHook != nullptr) {
        UnhookWindowsHookEx(g_cbtHook);
        g_cbtHook = nullptr;
    }
}

extern "C" __declspec(dllexport) void Aot_Stop()
{
    Aot_Unhook();
    EnumWindows(CleanupWindowsProc, 0);
}

void Aot_SetInstance(HINSTANCE instance)
{
    g_instance = instance;
}

void Aot_ReleaseMenuGlyphs()
{
    for (const MenuGlyph& glyph : g_menuGlyphs) {
        DeleteObject(glyph.bitmap);
    }
    g_menuGlyphs.clear();
}
