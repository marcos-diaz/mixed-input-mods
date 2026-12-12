// Horizon Forbidden West (v1.5.80.0) MKB input hook.
// Hooks FUN_1401c7460 and injects DirectInput left-stick X/Y floats into `outState`.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>

namespace mod::game {
namespace {

// `FUN_1401c7460` (Nixxes MKB input poll) signature.
using MkbPollFn = uint8_t(__fastcall*)(void* nxInputImpl, int deviceIndex, uint8_t* outState);

MkbPollFn g_origMkbPoll = nullptr; // Trampoline to original `FUN_1401c7460`

// Unique 25-byte prologue of FUN_1401c7460 in HorizonForbiddenWest.exe (.text RVA 0x1C7460).
constexpr uint8_t kMkbPollSig[] = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48,
    0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x60, 0xC5, 0xF8, 0x29, 0x70, 0xE8
};

// Detour for `FUN_1401c7460`; writes analog left-stick X/Y over `outState[0..1]`.
uint8_t __fastcall HookMkbPoll(void* nxInputImpl, int deviceIndex, uint8_t* outState) {
    // Run the original MKB poll first so keyboard/mouse state and UI mode stay intact.
    const uint8_t ret = g_origMkbPoll(nxInputImpl, deviceIndex, outState);

    // Poll the DirectInput left stick and overwrite the movement Vec2 when deflected.
    float stickX = 0.0f, stickY = 0.0f;
    if (outState && directinput::PollLeftStick(stickX, stickY)) {
        auto* moveXY = reinterpret_cast<float*>(outState);
        moveXY[0] = stickX;
        moveXY[1] = stickY;
    }

    return ret;
}

} // namespace

// Locates `FUN_1401c7460` in `HorizonForbiddenWest.exe` and installs a 15-byte inline hook.
bool Install() {
    // Verify we are loaded inside `HorizonForbiddenWest.exe`.
    if (!hook::IsHostExecutable(L"HorizonForbiddenWest.exe")) {
        return false;
    }

    // Locate the host executable's `.text` section.
    uint8_t* textStart = nullptr;
    size_t textSize = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) {
        return false;
    }

    // Scan `.text` for the unique prologue of `FUN_1401c7460`.
    uint8_t* target = hook::FindPattern(textStart, textSize, kMkbPollSig, sizeof(kMkbPollSig));
    if (!target) {
        return false;
    }

    // Install a 15-byte inline trampoline redirecting `FUN_1401c7460` to `HookMkbPoll`.
    void* tramp = nullptr;
    if (!hook::InstallInlineHook(target, 15, reinterpret_cast<void*>(&HookMkbPoll), &tramp)) {
        return false;
    }

    g_origMkbPoll = reinterpret_cast<MkbPollFn>(tramp);
    return true;
}

} // namespace mod::game
