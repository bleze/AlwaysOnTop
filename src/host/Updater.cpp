#include "Updater.h"

#include "AlwaysOnTop/Shared.h"
#include "AlwaysOnTop/Version.h"

#include <winhttp.h>

#include <cwctype>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr wchar_t kUserAgent[] = L"AlwaysOnTop-Updater/1.0";
constexpr wchar_t kGitHubHost[] = L"github.com";
constexpr wchar_t kRepoPath[] = L"bleze/AlwaysOnTop";

[[nodiscard]] HINTERNET OpenSession()
{
    return WinHttpOpen(
        kUserAgent,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
}

[[nodiscard]] HINTERNET OpenRequest(HINTERNET connection, const wchar_t* method, const std::wstring& path)
{
    if (connection == nullptr) {
        return nullptr;
    }

    return WinHttpOpenRequest(
        connection,
        method,
        path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);
}

// Follows redirects. Returns the final HTTP status, or 0 if there was no response.
[[nodiscard]] DWORD SendAndReceive(HINTERNET request)
{
    if (request == nullptr) {
        return 0;
    }

    if (!WinHttpSendRequest(
            request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        return 0;
    }

    if (!WinHttpReceiveResponse(request, nullptr)) {
        return 0;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
        request,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCode,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);

    return statusCode;
}

struct LatestRelease
{
    DWORD status = 0; // HTTP status, or 0 if there was no response.
    std::wstring tag; // Empty if there's no release.
};

// The page of the latest release redirects to ".../releases/tag/<tag>". Unlike
// GitHub's API, that has no hourly limit shared by everyone behind the same IP
// address.
[[nodiscard]] LatestRelease GetLatestRelease()
{
    LatestRelease release;

    HINTERNET session = OpenSession();
    HINTERNET connection = session != nullptr
        ? WinHttpConnect(session, kGitHubHost, INTERNET_DEFAULT_HTTPS_PORT, 0)
        : nullptr;
    HINTERNET request = OpenRequest(connection, L"HEAD", L"/" + std::wstring(kRepoPath) + L"/releases/latest");

    release.status = SendAndReceive(request);
    wchar_t url[1024] = {};
    DWORD urlSize = sizeof(url);
    if (release.status == 200 && WinHttpQueryOption(request, WINHTTP_OPTION_URL, url, &urlSize)) {
        constexpr std::wstring_view kTagPath = L"/releases/tag/";
        const std::wstring finalUrl = url;
        const auto tagPath = finalUrl.find(kTagPath);
        if (tagPath != std::wstring::npos) {
            release.tag = finalUrl.substr(tagPath + kTagPath.size());
        }
    }

    if (request != nullptr) {
        WinHttpCloseHandle(request);
    }
    if (connection != nullptr) {
        WinHttpCloseHandle(connection);
    }
    if (session != nullptr) {
        WinHttpCloseHandle(session);
    }

    return release;
}

[[nodiscard]] bool DownloadToFile(
    const std::wstring& host,
    const std::wstring& path,
    const std::wstring& destPath)
{
    HINTERNET session = OpenSession();
    HINTERNET connection = session != nullptr
        ? WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0)
        : nullptr;
    HINTERNET request = OpenRequest(connection, L"GET", path);

    bool ok = false;
    if (SendAndReceive(request) == 200) {
        HANDLE file = CreateFileW(
            destPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            bool writeFailed = false;
            DWORD available = 0;
            while (WinHttpQueryDataAvailable(request, &available) && available > 0) {
                std::vector<char> buffer(available);
                DWORD read = 0;
                if (!WinHttpReadData(request, buffer.data(), available, &read)) {
                    writeFailed = true;
                    break;
                }
                DWORD written = 0;
                if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read) {
                    writeFailed = true;
                    break;
                }
            }
            CloseHandle(file);
            ok = !writeFailed;
        }
    }

    if (request != nullptr) {
        WinHttpCloseHandle(request);
    }
    if (connection != nullptr) {
        WinHttpCloseHandle(connection);
    }
    if (session != nullptr) {
        WinHttpCloseHandle(session);
    }

    if (!ok) {
        DeleteFileW(destPath.c_str());
    }

    return ok;
}

struct ParsedVersion
{
    int major = 0;
    int minor = 0;
    int patch = 0;
};

[[nodiscard]] bool ParseVersion(std::wstring text, ParsedVersion& out)
{
    if (!text.empty() && (text[0] == L'v' || text[0] == L'V')) {
        text.erase(0, 1);
    }
    if (text.empty()) {
        return false;
    }

    int values[3] = {0, 0, 0};
    size_t start = 0;
    for (int index = 0; index < 3; ++index) {
        const auto dot = text.find(L'.', start);
        const bool isLast = dot == std::wstring::npos;
        const std::wstring part = text.substr(start, isLast ? std::wstring::npos : dot - start);
        if (part.empty()) {
            return false;
        }
        for (wchar_t c : part) {
            if (std::iswdigit(c) == 0) {
                return false;
            }
        }

        values[index] = std::stoi(part);
        if (isLast) {
            break;
        }
        start = dot + 1;
    }

    out.major = values[0];
    out.minor = values[1];
    out.patch = values[2];
    return true;
}

[[nodiscard]] bool IsNewerVersion(const ParsedVersion& latest, const ParsedVersion& current)
{
    if (latest.major != current.major) {
        return latest.major > current.major;
    }
    if (latest.minor != current.minor) {
        return latest.minor > current.minor;
    }
    return latest.patch > current.patch;
}

[[nodiscard]] bool LooksLikeExecutable(const std::wstring& path)
{
    HANDLE file = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    char header[2] = {};
    DWORD read = 0;
    const bool ok = ReadFile(file, header, sizeof(header), &read, nullptr) &&
        read == sizeof(header) && header[0] == 'M' && header[1] == 'Z';
    CloseHandle(file);
    return ok;
}

struct UpdateThreadArgs
{
    HWND notifyWindow = nullptr;
    bool manual = false;
};

void PostResult(HWND window, std::unique_ptr<UpdateResult> result)
{
    PostMessageW(window, kUpdateResultMessage, 0, reinterpret_cast<LPARAM>(result.release()));
}

DWORD WINAPI UpdateThreadProc(LPVOID param)
{
    const std::unique_ptr<UpdateThreadArgs> args(static_cast<UpdateThreadArgs*>(param));
    auto result = std::make_unique<UpdateResult>();
    result->manual = args->manual;

    const LatestRelease release = GetLatestRelease();
    if (release.status != 200) {
        result->hasError = true;
        result->message = release.status == 0
            ? L"Couldn't reach GitHub to check for updates."
            : L"GitHub couldn't check for updates right now (error " + std::to_wstring(release.status) +
                L"). Try again later.";
        PostResult(args->notifyWindow, std::move(result));
        return 0;
    }

    const std::wstring& tag = release.tag;

    ParsedVersion latest;
    ParsedVersion current;
    if (tag.empty() || !ParseVersion(tag, latest) || !ParseVersion(AOT_VERSION_STRING_W, current)) {
        result->hasError = true;
        result->message = L"Couldn't parse the latest release information.";
        PostResult(args->notifyWindow, std::move(result));
        return 0;
    }

    if (!IsNewerVersion(latest, current)) {
        result->upToDate = true;
        result->version = AOT_VERSION_STRING_W;
        PostResult(args->notifyWindow, std::move(result));
        return 0;
    }

    const std::wstring exeDownloadPath =
        L"/" + std::wstring(kRepoPath) + L"/releases/download/" + tag + L"/AlwaysOnTop.exe";
    const std::wstring dllDownloadPath = L"/" + std::wstring(kRepoPath) +
        L"/releases/download/" + tag + L"/AlwaysOnTopHook-" + StripVersionTagPrefix(tag) + L".dll";

    wchar_t tempDir[MAX_PATH] = {};
    GetTempPathW(static_cast<DWORD>(std::size(tempDir)), tempDir);
    const std::wstring stagedExePath = std::wstring(tempDir) + L"AlwaysOnTop-update.exe";
    const std::wstring stagedDllPath = std::wstring(tempDir) + L"AlwaysOnTopHook-update.dll";

    const bool exeOk = DownloadToFile(kGitHubHost, exeDownloadPath, stagedExePath) &&
        LooksLikeExecutable(stagedExePath);
    const bool dllOk = exeOk && DownloadToFile(kGitHubHost, dllDownloadPath, stagedDllPath) &&
        LooksLikeExecutable(stagedDllPath);

    if (!exeOk || !dllOk) {
        DeleteFileW(stagedExePath.c_str());
        DeleteFileW(stagedDllPath.c_str());
        result->hasError = true;
        result->message = L"Failed to download the update.";
        PostResult(args->notifyWindow, std::move(result));
        return 0;
    }

    result->readyToInstall = true;
    result->version = tag;
    result->stagedExePath = stagedExePath;
    result->stagedDllPath = stagedDllPath;
    PostResult(args->notifyWindow, std::move(result));
    return 0;
}

} // namespace

void CheckForUpdatesAsync(HWND notifyWindow, bool manual)
{
    auto args = std::make_unique<UpdateThreadArgs>();
    args->notifyWindow = notifyWindow;
    args->manual = manual;

    HANDLE thread = CreateThread(nullptr, 0, UpdateThreadProc, args.get(), 0, nullptr);
    if (thread != nullptr) {
        args.release();
        CloseHandle(thread);
    }
}
