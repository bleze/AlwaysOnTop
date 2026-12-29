#include "Settings.h"

#include <algorithm>

namespace {

constexpr wchar_t kKeyPath[] = L"Software\\AlwaysOnTop";
constexpr const wchar_t* kHotkeyValues[kHotkeyCount] = {
    L"HotkeyPin", L"HotkeyHide", L"HotkeyManage", L"HotkeyBoss"};
constexpr wchar_t kOutlineValue[] = L"OutlinePinned";
constexpr wchar_t kAutoPinValue[] = L"AutoPinApps";
constexpr wchar_t kBossValue[] = L"BossApps";

[[nodiscard]] DWORD ReadNumber(const wchar_t* name, DWORD fallback)
{
    DWORD value = 0;
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, kKeyPath, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS
        ? value
        : fallback;
}

[[nodiscard]] std::vector<std::wstring> ReadList(const wchar_t* name)
{
    std::vector<std::wstring> list;
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kKeyPath, name, RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) !=
        ERROR_SUCCESS) {
        return list;
    }
    std::vector<wchar_t> data(size / sizeof(wchar_t) + 2);
    size = static_cast<DWORD>(data.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, kKeyPath, name, RRF_RT_REG_MULTI_SZ, nullptr, data.data(), &size) !=
        ERROR_SUCCESS) {
        return list;
    }
    for (const wchar_t* entry = data.data(); *entry != L'\0'; entry += wcslen(entry) + 1) {
        list.emplace_back(entry);
    }
    return list;
}

void WriteNumber(HKEY key, const wchar_t* name, DWORD value)
{
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

void WriteList(HKEY key, const wchar_t* name, const std::vector<std::wstring>& list)
{
    std::wstring data;
    for (const std::wstring& entry : list) {
        data += entry;
        data += L'\0';
    }
    data += L'\0';
    RegSetValueExW(
        key, name, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(data.data()),
        static_cast<DWORD>(data.size() * sizeof(wchar_t)));
}

[[nodiscard]] auto FindApp(const std::vector<std::wstring>& apps, const std::wstring& app)
{
    return std::find_if(
        apps.begin(), apps.end(), [&app](const std::wstring& known) { return _wcsicmp(known.c_str(), app.c_str()) == 0; });
}

} // namespace

Settings& GetSettings()
{
    static Settings settings = [] {
        Settings loaded;
        for (int i = 0; i < kHotkeyCount; ++i) {
            loaded.hotkeys[i] = ReadNumber(kHotkeyValues[i], loaded.hotkeys[i]);
        }
        loaded.outlinePinned = ReadNumber(kOutlineValue, loaded.outlinePinned) != 0;
        loaded.autoPinApps = ReadList(kAutoPinValue);
        loaded.bossApps = ReadList(kBossValue);
        return loaded;
    }();
    return settings;
}

void SaveSettings()
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKeyPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        return;
    }
    const Settings& settings = GetSettings();
    for (int i = 0; i < kHotkeyCount; ++i) {
        WriteNumber(key, kHotkeyValues[i], settings.hotkeys[i]);
    }
    WriteNumber(key, kOutlineValue, settings.outlinePinned ? 1 : 0);
    WriteList(key, kAutoPinValue, settings.autoPinApps);
    WriteList(key, kBossValue, settings.bossApps);
    RegCloseKey(key);
}

bool ContainsApp(const std::vector<std::wstring>& apps, const std::wstring& app)
{
    return !app.empty() && FindApp(apps, app) != apps.end();
}

void ToggleApp(std::vector<std::wstring>& apps, const std::wstring& app)
{
    const auto known = FindApp(apps, app);
    if (known != apps.end()) {
        apps.erase(known);
    } else if (!app.empty()) {
        apps.push_back(app);
    }
}
