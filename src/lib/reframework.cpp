// Minimal REFramework native plugin entry point (`reframework/plugins/mixed_input.dll`).
// Defers `mod::game::Install()` until REFramework invokes `reframework_plugin_initialize`,
// avoiding work inside DllMain and avoiding proxy DLL collisions with REFramework's dinput8.dll.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "../headers/game.h"

#include <windows.h>

extern "C" __declspec(dllexport) bool reframework_plugin_initialize(const void*) {
    return mod::game::Install();
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}
