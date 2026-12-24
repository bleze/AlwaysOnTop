#include "ManagedWindows.h"

#include "AlwaysOnTop/Shared.h"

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

void UnpinWindow(HWND hwnd)
{
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void UnhideWindow(HWND hwnd)
{
    ShowWindow(hwnd, SW_SHOW);
    RemovePropW(hwnd, kHiddenProp);
    RemovePropW(hwnd, kHiddenInTrayProp);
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
