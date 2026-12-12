// Horizon Forbidden West (v1.5.80.0) MKB input hook.
// Hooks FUN_1401c7460 and injects DirectInput left-stick X/Y floats into `outState`.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>

namespace mod::game {
namespace {

using MkbPollFn = uint8_t(__fastcall*)(void* nxInputImpl, int deviceIndex, uint8_t* outState);

MkbPollFn g_origMkbPoll = nullptr;

// Unique 25-byte prologue of FUN_1401c7460 in HorizonForbiddenWest.exe (.text RVA 0x1C7460).
constexpr uint8_t kMkbPollSig[] = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48,
    0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x60, 0xC5, 0xF8, 0x29, 0x70, 0xE8
};

// Detour for Horizon Forbidden West's MKB input polling function (FUN_1401c7460).
// Calls the original function first so keyboard/mouse state and UI mode stay intact,
// then polls the DirectInput left stick and writes `(stickX, stickY)` over
// `outState[0..1]` whenever stick deflection is non-zero.
uint8_t __fastcall HookMkbPoll(void* nxInputImpl, int deviceIndex, uint8_t* outState) {
    const uint8_t ret = g_origMkbPoll(nxInputImpl, deviceIndex, outState);

    float stickX = 0.0f, stickY = 0.0f;
    if (outState && directinput::PollLeftStick(stickX, stickY)) {
        auto* moveXY = reinterpret_cast<float*>(outState);
        moveXY[0] = stickX;
        moveXY[1] = stickY;
    }

    return ret;
}

} // namespace

// Installs the Horizon Forbidden West MKB input hook during DLL startup.
// Verifies the host executable is `HorizonForbiddenWest.exe`, locates its `.text`
// section, scans for the unique 25-byte prologue of FUN_1401c7460, and installs a
// 15-byte inline trampoline detouring execution to `HookMkbPoll`.
bool Install() {
    if (!hook::IsHostExecutable(L"HorizonForbiddenWest.exe")) {
        return false;
    }

    uint8_t* textStart = nullptr;
    size_t textSize = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) {
        return false;
    }

    uint8_t* target = hook::FindPattern(textStart, textSize, kMkbPollSig, sizeof(kMkbPollSig));
    if (!target) {
        return false;
    }

    void* tramp = nullptr;
    if (!hook::InstallInlineHook(target, 15, reinterpret_cast<void*>(&HookMkbPoll), &tramp)) {
        return false;
    }

    g_origMkbPoll = reinterpret_cast<MkbPollFn>(tramp);
    return true;
}

} // namespace mod::game
