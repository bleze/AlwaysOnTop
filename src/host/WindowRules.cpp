#include "WindowRules.h"

#include "AlwaysOnTop/Shared.h"
#include "ManagedWindows.h"
#include "Settings.h"

#include <dwmapi.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

// New windows often get their title and final style only after they're shown,
// so they get a few chances to turn out to be one we should pin.
constexpr UINT kPendingIntervalMs = 250;
constexpr int kPendingAttempts = 12;

struct PendingWindow {
    HWND window;
    int attempts;
};

HWINEVENTHOOK g_showHook = nullptr;
HWINEVENTHOOK g_uncloakHook = nullptr;
std::vector<PendingWindow> g_pending;
UINT_PTR g_pendingTimer = 0;
std::vector<HWND> g_outlined;
HWND g_bossForeground = nullptr;

[[nodiscard]] std::vector<HWND> CollectWindows(bool (*matches)(HWND))
{
    struct Search {
        bool (*matches)(HWND);
        std::vector<HWND> found;
    } search = {matches, {}};
    EnumWindows(
        [](HWND hwnd, LPARAM lParam) -> BOOL {
            auto& state = *reinterpret_cast<Search*>(lParam);
            if (state.matches(hwnd)) {
                state.found.push_back(hwnd);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

// Once per window, so that one the user unpins stays unpinned.
void AutoPin(HWND hwnd)
{
    if (GetPropW(hwnd, kAutoPinnedProp) == nullptr &&
        ContainsApp(GetSettings().autoPinApps, GetWindowAppKey(hwnd))) {
        SetPropW(hwnd, kAutoPinnedProp, reinterpret_cast<HANDLE>(1));
        if (!IsPinned(hwnd)) {
            PinWindow(hwnd);
        }
    }
}

void NotifyHost()
{
    PostMessageW(
        FindWindowW(kHostWindowClassName, nullptr), RegisterWindowMessageW(kHiddenStateChangedMessageName), 0, 0);
}

void CALLBACK PendingTimerProc(HWND, UINT, UINT_PTR, DWORD)
{
    bool pinned = false;
    std::erase_if(g_pending, [&pinned](PendingWindow& pending) {
        if (IsOpenWindow(pending.window)) {
            AutoPin(pending.window);
            pinned = true;
            return true;
        }
        return !IsWindow(pending.window) || --pending.attempts <= 0;
    });
    if (g_pending.empty()) {
        KillTimer(nullptr, g_pendingTimer);
        g_pendingTimer = 0;
    }
    if (pinned) {
        NotifyHost();
    }
}

void CALLBACK WindowShownProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG object, LONG child, DWORD, DWORD)
{
    if (object != OBJID_WINDOW || child != CHILDID_SELF || hwnd == nullptr ||
        (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) != 0 || GetPropW(hwnd, kAutoPinnedProp) != nullptr) {
        return;
    }
    const bool known = std::any_of(
        g_pending.begin(), g_pending.end(), [hwnd](const PendingWindow& pending) { return pending.window == hwnd; });
    if (!known) {
        g_pending.push_back({hwnd, kPendingAttempts});
    }
    if (g_pendingTimer == 0) {
        g_pendingTimer = SetTimer(nullptr, 0, kPendingIntervalMs, PendingTimerProc);
    }
}

// Only Windows 11 has colored window borders. Elsewhere this does nothing.
void SetOutline(HWND hwnd, COLORREF color)
{
    constexpr DWORD kBorderColor = 34; // DWMWA_BORDER_COLOR
    DwmSetWindowAttribute(hwnd, kBorderColor, &color, sizeof(color));
}

constexpr COLORREF kDefaultOutline = 0xFFFFFFFF; // DWMWA_COLOR_DEFAULT

[[nodiscard]] COLORREF GetAccentColor()
{
    DWORD color = 0;
    DWORD size = sizeof(color);
    return RegGetValueW(
               HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, nullptr,
               &color, &size) == ERROR_SUCCESS
        ? color & 0xFFFFFF
        : RGB(0, 120, 215);
}

[[nodiscard]] bool IsPinnedByUs(HWND hwnd)
{
    return GetPropW(hwnd, kPinnedProp) != nullptr;
}

[[nodiscard]] bool IsHiddenByBossKey(HWND hwnd)
{
    return GetPropW(hwnd, kBossHiddenProp) != nullptr;
}

} // namespace

void StopAutoPin()
{
    for (HWINEVENTHOOK* hook : {&g_showHook, &g_uncloakHook}) {
        if (*hook != nullptr) {
            UnhookWinEvent(*hook);
            *hook = nullptr;
        }
    }
    if (g_pendingTimer != 0) {
        KillTimer(nullptr, g_pendingTimer);
        g_pendingTimer = 0;
    }
    g_pending.clear();
}

void ApplyAutoPin()
{
    if (GetSettings().autoPinApps.empty()) {
        StopAutoPin();
        return;
    }

    if (g_showHook == nullptr) {
        const auto watch = [](DWORD event) {
            return SetWinEventHook(
                event, event, nullptr, WindowShownProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        };
        g_showHook = watch(EVENT_OBJECT_SHOW);
        g_uncloakHook = watch(EVENT_OBJECT_UNCLOAKED); // How Store apps appear.
    }
    for (HWND hwnd : CollectWindows(IsOpenWindow)) {
        AutoPin(hwnd);
    }
    NotifyHost();
}

void PinAppWindows(const std::wstring& app)
{
    for (HWND hwnd : CollectWindows(IsOpenWindow)) {
        if (_wcsicmp(GetWindowAppKey(hwnd).c_str(), app.c_str()) == 0) {
            RemovePropW(hwnd, kAutoPinnedProp);
        }
    }
    ApplyAutoPin();
}

bool SyncPinnedWindows()
{
    const bool outline = GetSettings().outlinePinned;
    std::erase_if(g_outlined, [outline](HWND hwnd) {
        if (outline && IsPinnedByUs(hwnd) && IsPinned(hwnd)) {
            return false;
        }
        if (IsWindow(hwnd)) {
            SetOutline(hwnd, kDefaultOutline);
        }
        return true;
    });

    bool any = false;
    for (HWND hwnd : CollectWindows([](HWND window) { return IsPinnedByUs(window) || GetOpacity(window) != 100; })) {
        if (!IsPinned(hwnd)) {
            RemovePropW(hwnd, kPinnedProp);
            SetOpacity(hwnd, 100);
            continue;
        }
        any = true;
        if (outline && IsPinnedByUs(hwnd) && std::find(g_outlined.begin(), g_outlined.end(), hwnd) == g_outlined.end()) {
            SetOutline(hwnd, GetAccentColor());
            g_outlined.push_back(hwnd);
        }
    }
    return any;
}

void RefreshOutlineColor()
{
    const COLORREF color = GetAccentColor();
    for (HWND hwnd : g_outlined) {
        SetOutline(hwnd, color);
    }
}

bool ToggleBossKey()
{
    // Windows come topmost first. Showing them the other way around restores
    // their order.
    std::vector<HWND> hidden = CollectWindows(IsHiddenByBossKey);
    if (!hidden.empty()) {
        std::reverse(hidden.begin(), hidden.end());
        for (HWND hwnd : hidden) {
            UnhideWindow(hwnd);
        }
        SetForegroundWindow(IsWindow(g_bossForeground) ? g_bossForeground : hidden.back());
        g_bossForeground = nullptr;
        return true;
    }

    std::vector<HWND> targets = CollectWindows(
        [](HWND hwnd) { return IsOpenWindow(hwnd) && ContainsApp(GetSettings().bossApps, GetWindowAppKey(hwnd)); });
    if (targets.empty()) {
        return false;
    }
    // Their dialogs too, as those don't disappear along with them.
    for (HWND hwnd : CollectWindows([](HWND window) { return IsWindowVisible(window) && GetWindow(window, GW_OWNER) != nullptr; })) {
        if (std::find(targets.begin(), targets.end(), GetAncestor(hwnd, GA_ROOTOWNER)) != targets.end()) {
            targets.push_back(hwnd);
        }
    }

    const HWND foreground = GetForegroundWindow();
    bool any = false;
    for (HWND hwnd : targets) {
        if (HideManagedWindow(hwnd, HideKind::BossKey)) {
            any = true;
            if (hwnd == foreground) {
                g_bossForeground = hwnd;
            }
        }
    }
    return any;
}

void RemoveWindowEffects()
{
    for (HWND hwnd : g_outlined) {
        SetOutline(hwnd, kDefaultOutline);
    }
    g_outlined.clear();
    for (HWND hwnd : CollectWindows([](HWND window) { return GetOpacity(window) != 100; })) {
        SetOpacity(hwnd, 100);
    }
}
