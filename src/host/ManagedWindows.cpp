#include "ManagedWindows.h"

#include "AlwaysOnTop/Shared.h"

#include <objbase.h>

#include <initguid.h>

#include <dwmapi.h>
#include <propkey.h>
#include <propsys.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>

namespace {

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

    if (!IsPinned(hwnd) || !IsWindowVisible(hwnd) ||
        (GetSystemMenu(hwnd, FALSE) == nullptr && GetPropW(hwnd, kPinnedProp) == nullptr)) {
        return TRUE;
    }

    wchar_t title[256] = {};
    if (GetWindowTextW(hwnd, title, static_cast<int>(std::size(title))) == 0) {
        return TRUE;
    }

    windows->push_back(hwnd);
    return TRUE;
}

} // namespace

// Task Manager's topmost state belongs to its own setting (see
// IsTaskManagerWindow), so it's never listed as pinned or unpinned from here.
bool IsPinned(HWND hwnd)
{
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0 && !IsTaskManagerWindow(hwnd);
}

bool IsHidden(HWND hwnd)
{
    return GetPropW(hwnd, kHiddenProp) != nullptr;
}

bool IsHiddenInTray(HWND hwnd)
{
    return IsHidden(hwnd) && GetPropW(hwnd, kHiddenInTrayProp) != nullptr;
}

std::vector<HWND> CollectManagedWindows()
{
    // EnumWindows reports windows topmost first.
    std::vector<HWND> windows;
    EnumWindows(CollectManagedWindowsProc, reinterpret_cast<LPARAM>(&windows));
    return windows;
}

bool IsOpenWindow(HWND hwnd)
{
    if (!IsWindowVisible(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd || GetWindow(hwnd, GW_OWNER) != nullptr ||
        (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0 ||
        GetWindowTextLengthW(hwnd) == 0 || IsExcludedWindowClass(hwnd) || IsTaskManagerWindow(hwnd)) {
        return false;
    }
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    // Suspended Store apps and windows on other desktops are visible but cloaked.
    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return processId != GetCurrentProcessId() && cloaked == 0;
}

std::vector<HWND> CollectOpenWindows()
{
    std::vector<HWND> windows;
    EnumWindows(
        [](HWND hwnd, LPARAM lParam) -> BOOL {
            if (IsOpenWindow(hwnd) && !IsPinned(hwnd) && !IsHidden(hwnd)) {
                reinterpret_cast<std::vector<HWND>*>(lParam)->push_back(hwnd);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&windows));
    return windows;
}

std::wstring GetStoreAppId(HWND hwnd)
{
    wchar_t className[64] = {};
    GetClassNameW(hwnd, className, static_cast<int>(std::size(className)));
    if (wcscmp(className, L"ApplicationFrameWindow") != 0) {
        return {};
    }

    Microsoft::WRL::ComPtr<IPropertyStore> store;
    PROPVARIANT id;
    PropVariantInit(&id);
    std::wstring result;
    if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store))) &&
        SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &id)) && id.vt == VT_LPWSTR) {
        result = id.pwszVal;
    }
    PropVariantClear(&id);
    return result;
}

std::wstring GetWindowAppKey(HWND hwnd)
{
    const std::wstring storeApp = GetStoreAppId(hwnd);
    if (!storeApp.empty()) {
        return storeApp;
    }
    const std::wstring path = GetWindowProcessPath(hwnd);
    const std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
    // One we couldn't identify must not stand for all of them.
    return _wcsicmp(name.c_str(), L"ApplicationFrameHost.exe") == 0 ? std::wstring() : name;
}

std::wstring GetWindowProcessPath(HWND hwnd)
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

std::wstring GetProcessDisplayName(const std::wstring& processPath)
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

bool PinWindow(HWND hwnd)
{
    // SetWindowPos waits for the window's own thread.
    if (IsHungAppWindow(hwnd) ||
        !SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
        return false;
    }
    SetPropW(hwnd, kPinnedProp, reinterpret_cast<HANDLE>(1));
    return true;
}

bool UnpinWindow(HWND hwnd)
{
    if (IsHungAppWindow(hwnd) ||
        !SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
        return false;
    }
    RemovePropW(hwnd, kPinnedProp);
    SetOpacity(hwnd, 100);
    return true;
}

bool HideManagedWindow(HWND hwnd, HideKind kind)
{
    if (IsHungAppWindow(hwnd) || !SetPropW(hwnd, kHiddenProp, reinterpret_cast<HANDLE>(1))) {
        return false;
    }
    SetPropW(hwnd, kind == HideKind::Tray ? kHiddenInTrayProp : kBossHiddenProp, reinterpret_cast<HANDLE>(1));
    ShowWindow(hwnd, SW_HIDE);
    return true;
}

// The property holds what it takes to undo this: the opacity in the low byte,
// whether the window was layered already, and its original alpha.
constexpr UINT_PTR kWasLayered = 0x100;

int GetOpacity(HWND hwnd)
{
    const auto state = reinterpret_cast<UINT_PTR>(GetPropW(hwnd, kOpacityProp));
    return state != 0 ? static_cast<int>(state & 0xFF) : 100;
}

bool SetOpacity(HWND hwnd, int percent)
{
    auto state = reinterpret_cast<UINT_PTR>(GetPropW(hwnd, kOpacityProp));
    if (state == 0 && percent >= 100) {
        return true;
    }
    if (IsHungAppWindow(hwnd)) {
        return false;
    }

    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    COLORREF colorKey = 0;
    BYTE alpha = 255;
    DWORD flags = 0;
    if ((style & WS_EX_LAYERED) != 0 && !GetLayeredWindowAttributes(hwnd, &colorKey, &alpha, &flags)) {
        return false; // The app does its own transparency, which we can't add to.
    }
    if (state == 0) {
        const BYTE original = (flags & LWA_ALPHA) != 0 ? alpha : 255;
        state = (style & WS_EX_LAYERED) != 0 ? kWasLayered | static_cast<UINT_PTR>(original) << 16 : 0;
    }

    if (percent >= 100) {
        if ((state & kWasLayered) != 0) {
            SetLayeredWindowAttributes(hwnd, colorKey, static_cast<BYTE>(state >> 16), flags | LWA_ALPHA);
        } else {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
            RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
        }
        RemovePropW(hwnd, kOpacityProp);
        return true;
    }

    if ((style & WS_EX_LAYERED) == 0) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
    }
    if (!SetLayeredWindowAttributes(hwnd, colorKey, static_cast<BYTE>(percent * 255 / 100), flags | LWA_ALPHA)) {
        return false;
    }
    state = (state & ~static_cast<UINT_PTR>(0xFF)) | static_cast<UINT_PTR>(percent);
    return SetPropW(hwnd, kOpacityProp, reinterpret_cast<HANDLE>(state)) != FALSE;
}

void UnhideWindow(HWND hwnd)
{
    const bool byBossKey = GetPropW(hwnd, kBossHiddenProp) != nullptr;
    ShowWindow(hwnd, byBossKey ? SW_SHOWNA : SW_SHOW);
    RemovePropW(hwnd, kHiddenProp);
    RemovePropW(hwnd, kHiddenInTrayProp);
    RemovePropW(hwnd, kBossHiddenProp);
    if (byBossKey) {
        // It hid the window's dialogs as well.
        EnumWindows(
            [](HWND window, LPARAM owner) -> BOOL {
                if (GetPropW(window, kBossHiddenProp) != nullptr &&
                    GetAncestor(window, GA_ROOTOWNER) == reinterpret_cast<HWND>(owner)) {
                    ShowWindow(window, SW_SHOWNA);
                    RemovePropW(window, kHiddenProp);
                    RemovePropW(window, kBossHiddenProp);
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(hwnd));
    }
}

bool MovePinnedWindow(HWND hwnd, int steps)
{
    std::vector<HWND> pinned = CollectManagedWindows();
    std::erase_if(pinned, [](HWND window) { return !IsPinned(window); });

    const auto found = std::find(pinned.begin(), pinned.end(), hwnd);
    if (found == pinned.end()) {
        return false;
    }

    int index = static_cast<int>(found - pinned.begin());
    const int direction = steps < 0 ? -1 : 1;
    for (int moved = 0; moved != steps; moved += direction) {
        const int next = index + direction;
        if (next < 0 || next >= static_cast<int>(pinned.size())) {
            break;
        }

        // Always restack the upper of the two to just below the lower one.
        const HWND upper = pinned[(std::min)(index, next)];
        const HWND lower = pinned[(std::max)(index, next)];
        // SetWindowPos waits for the window's own thread, so a hung app would
        // hang us with it.
        if (IsHungAppWindow(upper) ||
            !SetWindowPos(upper, lower, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
            return false;
        }
        std::swap(pinned[index], pinned[next]);
        index = next;
    }
    return true;
}
