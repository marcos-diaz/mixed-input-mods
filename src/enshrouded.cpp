// Enshrouded (enshrouded.exe) MKB movement-stick input hook.
// Hooks FUN_1402499a0 (which inlines the movement-stick evaluator) and injects
// DirectInput left-stick X/Y floats into playerInput (+0x2B8 / +0x2BC) without
// switching the game out of KeyboardMouse mode.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>
#include <cstring>

namespace mod::game {
namespace {

// Player input update function (`FUN_1402499a0`) signature.
using UpdateInputFn = void(__fastcall*)(
    uint8_t* playerInput,
    void* param2,
    void* param3,
    void* param4,
    void* inputMapper,
    void* param6,
    void* param7,
    int32_t passIndex,
    uint64_t param9,
    int64_t deltaTimeNs,
    uint32_t param11,
    void* param12);

// Returns non-zero when gameplay input is blocked (menus/UI/unfocused).
using IsInputBlockedFn = uint8_t(__fastcall*)(void* inputMapper);

constexpr size_t kMoveXOffset     = 0x2B8u; // float (+Right)
constexpr size_t kMoveYOffset     = 0x2BCu; // float (+Forward)
constexpr size_t kInputModeOffset = 0x2C0u; // uint8_t (0 = KeyboardMouse)

UpdateInputFn    g_origUpdateInput = nullptr; // Trampoline to original `FUN_1402499a0`
IsInputBlockedFn g_isInputBlocked  = nullptr; // Resolved `FUN_140ec5750` input-block gate

// Unique 50-byte prologue of FUN_1402499a0 in enshrouded.exe (.text RVA 0x2499A0),
// ending on the `call rel32` (0xE8) to FUN_140ec5750 (IsInputBlocked).
// First 3 instructions (15 bytes) contain no RIP-relative operands:
//   4C 89 4C 24 20    mov [rsp+0x20], r9
//   4C 89 44 24 18    mov [rsp+0x18], r8
//   48 89 54 24 10    mov [rsp+0x10], rdx
constexpr uint8_t kUpdateInputSig[] = {
    0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44,
    0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10, 0x55,
    0x56, 0x57, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0x6C, 0x24, 0xB8, 0x48, 0x81, 0xEC,
    0x48, 0x01, 0x00, 0x00, 0x4C, 0x8B, 0xBD, 0xA0,
    0x00, 0x00, 0x00, 0x48, 0x8B, 0xF1, 0x49, 0x8B,
    0xCF, 0xE8
};

// Decodes a 32-bit RIP-relative `call` target from the displacement immediately after `0xE8`.
IsInputBlockedFn ResolveCallTarget(const uint8_t* dispAddr) {
    int32_t disp = 0;
    std::memcpy(&disp, dispAddr, sizeof(disp));
    return reinterpret_cast<IsInputBlockedFn>(dispAddr + 4 + disp);
}

// Detour for `FUN_1402499a0`; writes analog left-stick X/Y into `playerInput` on pass 0.
void __fastcall HookUpdateInput(
    uint8_t* playerInput,
    void* param2,
    void* param3,
    void* param4,
    void* inputMapper,
    void* param6,
    void* param7,
    int32_t passIndex,
    uint64_t param9,
    int64_t deltaTimeNs,
    uint32_t param11,
    void* param12) {
    // Check the input-blocked gate before calling the original update (matches engine timing).
    const bool blocked =
        g_isInputBlocked && inputMapper && (g_isInputBlocked(inputMapper) != 0);

    // Run the original input update so KBM state and non-movement actions stay intact.
    g_origUpdateInput(
        playerInput, param2, param3, param4, inputMapper, param6,
        param7, passIndex, param9, deltaTimeNs, param11, param12);

    // Only inject on the primary movement pass (`passIndex == 0`) when gameplay input is unblocked.
    if (passIndex != 0 || blocked || !playerInput) {
        return;
    }

    // Poll the DirectInput left stick and overwrite movement floats while keeping mode = KBM (0).
    float stickX = 0.0f, stickY = 0.0f;
    if (directinput::PollLeftStick(stickX, stickY)) {
        *reinterpret_cast<float*>(playerInput + kMoveXOffset) = stickX;
        *reinterpret_cast<float*>(playerInput + kMoveYOffset) = stickY;
        playerInput[kInputModeOffset] = 0;
    }
}

} // namespace

// Scans `enshrouded.exe` for `FUN_1402499a0`, resolves `IsInputBlocked`, and installs the hook.
bool Install() {
    // Verify we are loaded inside `enshrouded.exe`.
    if (!hook::IsHostExecutable(L"enshrouded.exe")) {
        return false;
    }

    // Locate the host executable's `.text` section.
    uint8_t* textStart = nullptr;
    size_t textSize = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) {
        return false;
    }

    // Find `FUN_1402499a0` and ensure 4 trailing bytes remain for the `call IsInputBlocked` rel32.
    uint8_t* target = hook::FindPattern(textStart, textSize, kUpdateInputSig, sizeof(kUpdateInputSig));
    if (!target || static_cast<size_t>((textStart + textSize) - target) < sizeof(kUpdateInputSig) + 4) {
        return false;
    }

    // Resolve the `IsInputBlocked` gate function from the trailing `call rel32`.
    g_isInputBlocked = ResolveCallTarget(target + sizeof(kUpdateInputSig));

    // Install a 15-byte inline trampoline on `FUN_1402499a0`.
    void* tramp = nullptr;
    if (!hook::InstallInlineHook(target, 15, reinterpret_cast<void*>(&HookUpdateInput), &tramp)) {
        return false;
    }

    g_origUpdateInput = reinterpret_cast<UpdateInputFn>(tramp);
    return true;
}

} // namespace mod::game
