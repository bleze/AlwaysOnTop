#include "Helper32.h"

#include "AlwaysOnTop/Shared.h"
#include "AlwaysOnTop/Version.h"
#include "resource.h"

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <memory>
#include <vector>

namespace {

const std::wstring kHelperName = std::wstring(kHelper32Prefix) + AOT_VERSION_STRING_W L".exe";
const std::wstring kHookDll32Name = std::wstring(kHookDll32Prefix) + AOT_VERSION_STRING_W L".dll";
constexpr DWORD kStopTimeoutMs = 2000;

HANDLE g_helperProcess = nullptr;
HANDLE g_stopEvent = nullptr;

[[nodiscard]] bool FileHasContent(const std::wstring& path, const BYTE* data, DWORD size)
{
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    bool same = false;
    LARGE_INTEGER fileSize = {};
    if (GetFileSizeEx(file, &fileSize) && fileSize.QuadPart == size) {
        std::vector<BYTE> content(size);
        DWORD read = 0;
        same = ReadFile(file, content.data(), size, &read, nullptr) && read == size &&
            std::equal(content.begin(), content.end(), data);
    }
    CloseHandle(file);
    return same;
}

// The files travel inside the exe because the updater in versions up to 0.7.3
// only downloads the exe and the 64-bit DLL.
[[nodiscard]] bool EnsureFile(const std::wstring& path, int resourceId)
{
    const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    const HGLOBAL loaded = resource != nullptr ? LoadResource(nullptr, resource) : nullptr;
    const auto* data = loaded != nullptr ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
    if (data == nullptr) {
        return false;
    }
    const DWORD size = SizeofResource(nullptr, resource);
    if (FileHasContent(path, data, size)) {
        return true;
    }

    HANDLE file =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, data, size, &written, nullptr) && written == size;
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(path.c_str());
    }
    return ok;
}

// Starts the helper with only the two given handles inherited.
[[nodiscard]] HANDLE LaunchHelper(const std::wstring& path, HANDLE stopEvent, HANDLE hostProcess)
{
    SIZE_T attributesSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributesSize);
    const auto buffer = std::make_unique<BYTE[]>(attributesSize);
    const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.get());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributesSize)) {
        return nullptr;
    }

    HANDLE inherited[] = {stopEvent, hostProcess};
    PROCESS_INFORMATION processInfo = {};
    if (UpdateProcThreadAttribute(
            attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr)) {
        wchar_t handles[32] = {};
        // Handle values always fit in 32 bits, so the helper can take them as is.
        swprintf_s(handles, L" %lx %lx", HandleToULong(stopEvent), HandleToULong(hostProcess));
        std::wstring commandLine = L"\"" + path + L"\"" + handles;

        STARTUPINFOEXW startupInfo = {};
        startupInfo.StartupInfo.cb = sizeof(startupInfo);
        startupInfo.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
        startupInfo.lpAttributeList = attributes;
        if (CreateProcessW(
                path.c_str(), commandLine.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr,
                nullptr, &startupInfo.StartupInfo, &processInfo)) {
            CloseHandle(processInfo.hThread);
        }
    }
    DeleteProcThreadAttributeList(attributes);
    return processInfo.hProcess;
}

} // namespace

bool StartHelper32(const std::wstring& directory)
{
    if (g_helperProcess != nullptr) {
        return true;
    }

    const std::wstring helperPath = directory + L"\\" + kHelperName;
    if (directory.empty() || !EnsureFile(directory + L"\\" + kHookDll32Name, IDR_HOOK_DLL32) ||
        !EnsureFile(helperPath, IDR_HELPER32)) {
        return false;
    }

    SECURITY_ATTRIBUTES inheritable = {sizeof(inheritable), nullptr, TRUE};
    g_stopEvent = CreateEventW(&inheritable, TRUE, FALSE, nullptr);
    HANDLE self = nullptr;
    if (g_stopEvent != nullptr &&
        DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self, SYNCHRONIZE, TRUE, 0)) {
        g_helperProcess = LaunchHelper(helperPath, g_stopEvent, self);
        CloseHandle(self);
    }

    if (g_helperProcess == nullptr) {
        StopHelper32();
        return false;
    }
    return true;
}

void StopHelper32()
{
    if (g_stopEvent != nullptr) {
        SetEvent(g_stopEvent);
    }
    if (g_helperProcess != nullptr) {
        WaitForSingleObject(g_helperProcess, kStopTimeoutMs);
        CloseHandle(g_helperProcess);
        g_helperProcess = nullptr;
    }
    if (g_stopEvent != nullptr) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
}

bool IsCurrentHelper32File(const wchar_t* fileName)
{
    return _wcsicmp(fileName, kHelperName.c_str()) == 0 || _wcsicmp(fileName, kHookDll32Name.c_str()) == 0;
}
