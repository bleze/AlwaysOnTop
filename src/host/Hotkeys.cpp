#include "Hotkeys.h"

namespace {

bool g_registered[kHotkeyCount] = {};
bool g_taken[kHotkeyCount] = {};

} // namespace

void UnregisterHotkeys(HWND hwnd)
{
    for (int i = 0; i < kHotkeyCount; ++i) {
        if (g_registered[i]) {
            UnregisterHotKey(hwnd, i);
        }
        g_registered[i] = false;
        g_taken[i] = false;
    }
}

void RegisterHotkeys(HWND hwnd)
{
    UnregisterHotkeys(hwnd);
    for (int i = 0; i < kHotkeyCount; ++i) {
        const DWORD hotkey = GetSettings().hotkeys[i];
        if (hotkey != 0) {
            g_registered[i] = RegisterHotKey(hwnd, i, HIWORD(hotkey) | MOD_NOREPEAT, LOWORD(hotkey)) != FALSE;
            g_taken[i] = !g_registered[i];
        }
    }
}

bool IsHotkeyTaken(HotkeyAction action)
{
    return g_taken[action];
}

std::wstring FormatHotkey(DWORD hotkey)
{
    if (hotkey == 0) {
        return {};
    }

    const UINT modifiers = HIWORD(hotkey);
    std::wstring text;
    text += (modifiers & MOD_CONTROL) != 0 ? L"Ctrl+" : L"";
    text += (modifiers & MOD_WIN) != 0 ? L"Win+" : L"";
    text += (modifiers & MOD_ALT) != 0 ? L"Alt+" : L"";
    text += (modifiers & MOD_SHIFT) != 0 ? L"Shift+" : L"";

    const UINT key = LOWORD(hotkey);
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) {
        return text + static_cast<wchar_t>(key);
    }
    const UINT scanCode = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    const bool extended = HIBYTE(scanCode) == 0xE0 || (key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT ||
        key == VK_DELETE;
    wchar_t name[64] = {};
    GetKeyNameTextW(
        static_cast<LONG>(LOBYTE(scanCode)) << 16 | (extended ? 1L << 24 : 0), name, static_cast<int>(std::size(name)));
    return text + name;
}
