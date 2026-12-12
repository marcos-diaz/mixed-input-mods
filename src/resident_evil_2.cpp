// Resident Evil 2 Remake (`re2.exe`, RE Engine DX12/RT) MKB movement-stick input hook.
// Hooks FUN_141b09af0 (app.ropeway.AnalogStick.update) and injects DirectInput left-stick
// X/Y floats exclusively on the Keyboard/Mouse LStick call site inside FUN_141bd9700
// (app.ropeway.InputUnit.update), keeping InputMode in KBM without affecting RStick mouse aim.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>
#include <cstring>

namespace mod::game {
namespace {

struct ViaVec2 {
    float x;
    float y;
};

// void __fastcall app.ropeway.AnalogStick.update(
//     void* vmCtx, void* analogStick, ViaVec2* axis, ViaVec2* rawAxis)
using AnalogStickUpdateFn = void(__fastcall*)(
    void* vmCtx,
    void* analogStick,
    ViaVec2* axis,
    ViaVec2* rawAxis);

AnalogStickUpdateFn g_origAnalogStickUpdate = nullptr;
const void*         g_kbLStickRetAddr       = nullptr;

// Unique 32-byte prologue of FUN_141b09af0 (app.ropeway.AnalogStick.update) in re2.exe
// (.text RVA 0x1B09AF0). First 4 instructions (15 bytes) contain no RIP-relative operands:
//   48 89 5C 24 18          mov [rsp+0x18], rbx
//   57                      push rdi
//   48 83 EC 50             sub rsp, 0x50
//   F3 41 0F 10 00          movss xmm0, [r8]
constexpr uint8_t kAnalogStickUpdateSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83,
    0xEC, 0x50, 0xF3, 0x41, 0x0F, 0x10, 0x00, 0x48,
    0x8B, 0xDA, 0x0F, 0x28, 0x54, 0x24, 0x20, 0x48,
    0x8B, 0xF9, 0xF3, 0x41, 0x0F, 0x10, 0x48, 0x04
};

// Unique 30-byte sequence at FUN_141bd9700 + 0x500 (app.ropeway.InputUnit.update,
// .text RVA 0x1BD9C00) ending on the `call rel32` (0xE8) to AnalogStick.update for the
// Keyboard/Mouse LStick branch. Return address is `match + sizeof(sig) + 4` (RVA 0x1BD9C22).
constexpr uint8_t kKbLStickCallSig[] = {
    0xF3, 0x0F, 0x11, 0x44, 0x24, 0x48,
    0x66, 0x0F, 0x5A, 0xFB,
    0x48, 0x85, 0xD2,
    0x0F, 0x84, 0x8F, 0x02, 0x00, 0x00,
    0x4C, 0x8D, 0x4C, 0x24, 0x40,
    0x4C, 0x8D, 0x44, 0x24, 0x50,
    0xE8
};

// Resolves a 32-bit RIP-relative call target from the displacement address following 0xE8.
const uint8_t* ResolveCallTarget(const uint8_t* dispAddr) {
    int32_t disp = 0;
    std::memcpy(&disp, dispAddr, sizeof(disp));
    return dispAddr + 4 + disp;
}

// Detour for app.ropeway.AnalogStick.update (FUN_141b09af0).
// Checks the return address to filter exclusively for InputUnit.update's KBM LStick call;
// when the DirectInput left stick is deflected, substitutes `(stickX, stickY)` (+Right, +Forward)
// so AnalogStick computes continuous Angle, Magnitude, and Power while InputMode stays on KBM.
void __fastcall HookAnalogStickUpdate(
    void* vmCtx,
    void* analogStick,
    ViaVec2* axis,
    ViaVec2* rawAxis) {
    if (__builtin_return_address(0) == g_kbLStickRetAddr && axis && rawAxis) {
        float stickX = 0.0f, stickY = 0.0f;
        if (directinput::PollLeftStick(stickX, stickY)) {
            ViaVec2 newAxis{ stickX, stickY };
            ViaVec2 newRawAxis{ stickX, stickY };
            g_origAnalogStickUpdate(vmCtx, analogStick, &newAxis, &newRawAxis);
            return;
        }
    }

    g_origAnalogStickUpdate(vmCtx, analogStick, axis, rawAxis);
}

} // namespace

// Installs the Resident Evil 2 Remake MKB movement-stick hook during DLL startup.
// Verifies the host executable is `re2.exe`, locates its `.text` section, scans for
// FUN_141b09af0 and the KBM LStick call site in FUN_141bd9700, validates the call target,
// and installs a 15-byte inline trampoline detouring execution to `HookAnalogStickUpdate`.
bool Install() {
    if (!hook::IsHostExecutable(L"re2.exe")) {
        return false;
    }

    uint8_t* textStart = nullptr;
    size_t textSize = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) {
        return false;
    }

    uint8_t* target = hook::FindPattern(
        textStart, textSize, kAnalogStickUpdateSig, sizeof(kAnalogStickUpdateSig));
    uint8_t* kbCallMatch = hook::FindPattern(
        textStart, textSize, kKbLStickCallSig, sizeof(kKbLStickCallSig));
    if (!target || !kbCallMatch ||
        static_cast<size_t>((textStart + textSize) - kbCallMatch) < sizeof(kKbLStickCallSig) + 4) {
        return false;
    }

    const uint8_t* callDisp = kbCallMatch + sizeof(kKbLStickCallSig);
    if (ResolveCallTarget(callDisp) != target) {
        return false;
    }

    g_kbLStickRetAddr = callDisp + 4;

    void* tramp = nullptr;
    if (!hook::InstallInlineHook(
            target, 15, reinterpret_cast<void*>(&HookAnalogStickUpdate), &tramp)) {
        return false;
    }

    g_origAnalogStickUpdate = reinterpret_cast<AnalogStickUpdateFn>(tramp);
    return true;
}

} // namespace mod::game
