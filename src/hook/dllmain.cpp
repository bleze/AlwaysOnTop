#include <windows.h>

void Aot_SetInstance(HINSTANCE instance);
void Aot_ReleaseMenuGlyphs();

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        Aot_SetInstance(instance);
        DisableThreadLibraryCalls(instance);
    } else if (reason == DLL_PROCESS_DETACH && reserved == nullptr) {
        // Unloaded from a process that lives on; at process exit Windows
        // cleans up by itself.
        Aot_ReleaseMenuGlyphs();
    }

    return TRUE;
}