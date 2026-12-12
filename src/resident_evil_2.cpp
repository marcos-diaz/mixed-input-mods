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

// RE Engine 2D float vector passed to `AnalogStick.update`.
struct ViaVec2 {
    float x;
    float y;
};

// `app.ropeway.AnalogStick.update(vmCtx, analogStick, axis, rawAxis)` signature.
using AnalogStickUpdateFn = void(__fastcall*)(
    void* vmCtx,
    void* analogStick,
    ViaVec2* axis,
    ViaVec2* rawAxis);

AnalogStickUpdateFn g_origAnalogStickUpdate = nullptr; // Trampoline to original `AnalogStick.update`
const void*         g_kbLStickRetAddr       = nullptr; // Exact return address of the KBM LStick call site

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

// Decodes a 32-bit RIP-relative `call` target from the displacement immediately after `0xE8`.
const uint8_t* ResolveCallTarget(const uint8_t* dispAddr) {
    int32_t disp = 0;
    std::memcpy(&disp, dispAddr, sizeof(disp));
    return dispAddr + 4 + disp;
}

// Detour for `AnalogStick.update`; substitutes left-stick X/Y only for InputUnit's KBM LStick call.
void __fastcall HookAnalogStickUpdate(
    void* vmCtx,
    void* analogStick,
    ViaVec2* axis,
    ViaVec2* rawAxis) {
    // Filter by caller return address so RStick mouse aim and gamepad paths are untouched.
    if (__builtin_return_address(0) == g_kbLStickRetAddr && axis && rawAxis) {
        // Poll the DirectInput left stick; if deflected, feed it into `AnalogStick.update`.
        float stickX = 0.0f, stickY = 0.0f;
        if (directinput::PollLeftStick(stickX, stickY)) {
            ViaVec2 newAxis{ stickX, stickY };
            ViaVec2 newRawAxis{ stickX, stickY };
            g_origAnalogStickUpdate(vmCtx, analogStick, &newAxis, &newRawAxis);
            return;
        }
    }

    // Pass through untouched for WASD (stick centered) and all other callers.
    g_origAnalogStickUpdate(vmCtx, analogStick, axis, rawAxis);
}

} // namespace

// Scans `re2.exe` for `AnalogStick.update` and its KBM LStick call site, then installs the hook.
bool Install() {
    // Verify we are loaded inside `re2.exe`.
    if (!hook::IsHostExecutable(L"re2.exe")) {
        return false;
    }

    // Locate the host executable's `.text` section.
    uint8_t* textStart = nullptr;
    size_t textSize = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) {
        return false;
    }

    // Locate `AnalogStick.update` and the KBM LStick `call` site inside `InputUnit.update`.
    uint8_t* target = hook::FindPattern(
        textStart, textSize, kAnalogStickUpdateSig, sizeof(kAnalogStickUpdateSig));
    uint8_t* kbCallMatch = hook::FindPattern(
        textStart, textSize, kKbLStickCallSig, sizeof(kKbLStickCallSig));
    if (!target || !kbCallMatch ||
        static_cast<size_t>((textStart + textSize) - kbCallMatch) < sizeof(kKbLStickCallSig) + 4) {
        return false;
    }

    // Confirm the `call rel32` at `kbCallMatch` actually targets `AnalogStick.update`.
    const uint8_t* callDisp = kbCallMatch + sizeof(kKbLStickCallSig);
    if (ResolveCallTarget(callDisp) != target) {
        return false;
    }

    // Record the exact instruction address immediately following the 5-byte `call` as our filter.
    g_kbLStickRetAddr = callDisp + 4;

    // Install a 15-byte inline trampoline on `AnalogStick.update`.
    void* tramp = nullptr;
    if (!hook::InstallInlineHook(
            target, 15, reinterpret_cast<void*>(&HookAnalogStickUpdate), &tramp)) {
        return false;
    }

    g_origAnalogStickUpdate = reinterpret_cast<AnalogStickUpdateFn>(tramp);
    return true;
}

} // namespace mod::game
