// Generic proxy DLL entry point linked into `dinput8`, `version`, and `winmm` builds.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "../headers/game.h"

#include <windows.h>

// Invoked by the Windows loader when the proxy DLL attaches to the host process.
BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        // Suppress unused `DLL_THREAD_ATTACH`/`DLL_THREAD_DETACH` notifications.
        DisableThreadLibraryCalls(hinstDLL);
        // Install the per-game input hook (must remain loader-lock safe).
        mod::game::Install();
    }
    // Always return TRUE so the game still launches normally even if hooking fails.
    return TRUE;
}
