// 32-bit companion to AlwaysOnTop.exe. Windows only loads a hook DLL into
// processes of the same bitness, so this installs the 32-bit build of the hook
// DLL for 32-bit apps. The host starts it, and it runs until told to stop or
// until the host is gone.

#include "AlwaysOnTop/Shared.h"
#include "AlwaysOnTop/Version.h"

#include <shellapi.h>

#include <cwchar>
#include <iterator>
#include <string>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // Handles inherited from the host: its stop event and its own process.
    int argumentCount = 0;
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    if (arguments == nullptr || argumentCount != 3) {
        return 1;
    }
    HANDLE stopSignals[2] = {};
    for (int i = 0; i < 2; ++i) {
        stopSignals[i] = reinterpret_cast<HANDLE>(static_cast<UINT_PTR>(wcstoul(arguments[i + 1], nullptr, 16)));
    }
    LocalFree(arguments);

    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) {
        return 1;
    }
    std::wstring dllPath(path);
    dllPath.resize(dllPath.find_last_of(L"\\/") + 1);
    dllPath += kHookDll32Prefix;
    dllPath += AOT_VERSION_STRING_W L".dll";

    const HMODULE module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr) {
        return 1;
    }
    const auto start = reinterpret_cast<bool (*)()>(GetProcAddress(module, kStartHooksExport));
    const auto unhook = reinterpret_cast<void (*)()>(GetProcAddress(module, kUnhookOnlyExport));
    if (start == nullptr || unhook == nullptr) {
        return 1;
    }

    int exitCode = 1;
    if (start()) {
        // Windows may call hooks for 64-bit processes on this thread, so it
        // has to keep pumping messages or it would hold those processes up.
        for (;;) {
            const DWORD result = MsgWaitForMultipleObjectsEx(
                static_cast<DWORD>(std::size(stopSignals)), stopSignals, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result != WAIT_OBJECT_0 + std::size(stopSignals)) {
                exitCode = result == WAIT_FAILED ? 1 : 0;
                break;
            }
            MSG message = {};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                DispatchMessageW(&message);
            }
        }
    }

    // The host cleans up menus and hidden windows, 32-bit ones included.
    unhook();
    return exitCode;
}
