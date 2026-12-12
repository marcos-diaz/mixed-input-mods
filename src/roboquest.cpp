// Roboquest (RoboQuest-Win64-Shipping.exe, Unreal Engine 4.26) MKB movement-axis input hook.
// Hooks FUN_143404850 (UPlayerInput::DetermineAxisValue) and injects unit-circle-clamped
// DirectInput8 left-stick X/Y floats for the KBM `MoveRight` / `MoveForward` FName axes
// while the game is unpaused and the viewport is accepting game input (`!bIgnoreInput`).

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>
#include <iterator>

namespace mod::game {
namespace {

// `UPlayerInput::DetermineAxisValue(this, axisBinding, bGamePaused, keysToConsume)` signature.
using DetermineAxisValueFn = float(__fastcall*)(
    void* playerInput, void* axisBinding, uint8_t bGamePaused, void* keysToConsume);

DetermineAxisValueFn g_origDetermineAxisValue = nullptr; // Trampoline to original `DetermineAxisValue`
const uint32_t*      g_moveRightId            = nullptr; // Runtime `FName::ComparisonIndex` global for `MoveRight`
const uint32_t*      g_moveForwardId          = nullptr; // Runtime `FName::ComparisonIndex` global for `MoveForward`

// UE4.26 object/struct field offsets verified from RoboQuest-Win64-Shipping.exe:
// - `FInputAxisBinding`: `FName AxisName` at +0x04 (`ComparisonIndex` +0x04, `Number` +0x08).
// - `UObject`: `ObjectFlags` at +0x08 (`RF_ClassDefaultObject = 0x10`), `OuterPrivate` at +0x20.
// - `APlayerController`: `Player` (`ULocalPlayer*`) at +0x298.
// - `ULocalPlayer`: `ViewportClient` (`UGameViewportClient*`) at +0x70.
// - `UGameViewportClient`: `bIgnoreInput` at +0x359 (`0` = game input, `1` = `FInputModeUIOnly`).
constexpr size_t   kBindingAxisNameOff     = 0x04;
constexpr size_t   kBindingAxisNumberOff   = 0x08;
constexpr size_t   kUObjectFlagsOff        = 0x08;
constexpr uint8_t  kRfClassDefaultObject   = 0x10;
constexpr size_t   kUObjectOuterOff        = 0x20;
constexpr size_t   kControllerPlayerOff    = 0x298;
constexpr size_t   kLocalPlayerViewportOff = 0x70;
constexpr size_t   kViewportIgnoreInputOff = 0x359;

// Unique 49-byte prologue of FUN_143404850 (UPlayerInput::DetermineAxisValue) in
// RoboQuest-Win64-Shipping.exe (.text RVA 0x3404850).
// First 7 instructions (20 bytes) contain zero RIP-relative operands:
//   40 53                   push rbx
//   55                      push rbp
//   41 54                   push r12
//   41 55                   push r13
//   41 56                   push r14
//   48 83 EC 60             sub rsp, 0x60
//   F6 81 B4 02 00 00 01    test byte ptr [rcx+0x2b4], 1
constexpr uint8_t kDetermineAxisValueSig[] = {
    0x40, 0x53, 0x55, 0x41, 0x54, 0x41, 0x55, 0x41,
    0x56, 0x48, 0x83, 0xEC, 0x60, 0xF6, 0x81, 0xB4,
    0x02, 0x00, 0x00, 0x01, 0x4D, 0x8B, 0xE1, 0x0F,
    0x29, 0x7C, 0x24, 0x40, 0x45, 0x0F, 0xB6, 0xE8,
    0x48, 0x8B, 0xEA, 0x4C, 0x8B, 0xF1, 0x75, 0x09,
    0x48, 0x8B, 0x01, 0xFF, 0x90, 0x98, 0x02, 0x00,
    0x00
};

// Unique 68-byte prefix of FUN_14133fdb0 (AAPlayerController::GetMoveInput) in
// RoboQuest-Win64-Shipping.exe (.text RVA 0x133FDB0), ending immediately before the
// RIP-relative disp32 for the `MoveRight` FName global (+0x44); the `MoveForward`
// FName global disp32 is at +0x17.
constexpr int16_t kGetMoveInputSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
    0xEC, 0x30, 0x80, 0xB9, 0x88, 0x05, 0x00, 0x00,
    0x01, 0x48, 0x8B, 0xFA, 0x48, 0x8B, 0x15,
    hook::kAny, hook::kAny, hook::kAny, hook::kAny, // +0x17: MoveForward FName global
    0x48, 0x8B, 0xD9, 0x48, 0x0F, 0x44, 0x15,
    hook::kAny, hook::kAny, hook::kAny, hook::kAny, // +0x22: GamepadMoveForward FName global
    0x48, 0x8B, 0x89, 0xF8, 0x00, 0x00, 0x00, 0x0F,
    0x29, 0x74, 0x24, 0x20, 0xE8,
    hook::kAny, hook::kAny, hook::kAny, hook::kAny, // +0x33: UInputComponent::GetAxisValue
    0x80, 0xBB, 0x88, 0x05, 0x00, 0x00, 0x01, 0x0F,
    0x28, 0xF0, 0x48, 0x8B, 0x15                    // +0x44: MoveRight FName global
};

// Verifies the FName is valid/unnumbered and the UE4 viewport is accepting game input (`!bIgnoreInput`).
bool IsGameViewportInputAllowed(
    const uint8_t* playerInput, const uint8_t* binding, uint32_t actionId) {
    // Reject uninitialized FName (0) or numbered FName instances (`Number != 0`).
    if (actionId == 0) return false;
    if (*reinterpret_cast<const uint32_t*>(binding + kBindingAxisNumberOff) != 0) return false;
    // Skip Class Default Objects (CDOs) which do not belong to an active player controller.
    if ((playerInput[kUObjectFlagsOff] & kRfClassDefaultObject) != 0) return false;

    // Walk `UPlayerInput -> OuterPrivate (APlayerController) -> Player (ULocalPlayer) -> ViewportClient`.
    const auto* pc = *reinterpret_cast<const uint8_t* const*>(playerInput + kUObjectOuterOff);
    if (!pc) return false;
    const auto* lp = *reinterpret_cast<const uint8_t* const*>(pc + kControllerPlayerOff);
    if (!lp) return false;
    const auto* vp = *reinterpret_cast<const uint8_t* const*>(lp + kLocalPlayerViewportOff);
    if (!vp) return false;

    // Allow movement only when the viewport is not in `FInputModeUIOnly` (`bIgnoreInput == 0`).
    return vp[kViewportIgnoreInputOff] == 0;
}

// Detour for `UPlayerInput::DetermineAxisValue`; injects clamped stick X/Y for `MoveRight`/`MoveForward`.
float __fastcall HookDetermineAxisValue(
    void* playerInput, void* axisBinding, uint8_t bGamePaused, void* keysToConsume) {
    // Run the original evaluator first so WASD and non-movement bindings work untouched.
    const float ret = g_origDetermineAxisValue(playerInput, axisBinding, bGamePaused, keysToConsume);
    // Ignore paused state or null pointers before checking axis names.
    if (!playerInput || !axisBinding || bGamePaused != 0) return ret;

    // Match the binding's `FName::ComparisonIndex` against the resolved `MoveRight` / `MoveForward` IDs.
    const auto* binding  = static_cast<const uint8_t*>(axisBinding);
    const uint32_t id    = *reinterpret_cast<const uint32_t*>(binding + kBindingAxisNameOff);
    const bool isX       = (id == *g_moveRightId);
    const bool isY       = !isX && (id == *g_moveForwardId);
    if (!isX && !isY) return ret;

    // Poll the unit-circle-clamped left stick and gate on viewport game-input mode.
    float sx = 0.0f, sy = 0.0f;
    if (!directinput::PollLeftStickClamped(sx, sy)) return ret;
    if (!IsGameViewportInputAllowed(static_cast<const uint8_t*>(playerInput), binding, id)) {
        return ret;
    }

    return isX ? sx : sy;
}

} // namespace

// Resolves `DetermineAxisValue` and `MoveRight`/`MoveForward` FName globals, then installs the hook.
bool Install() {
    // Verify we are loaded inside `RoboQuest-Win64-Shipping.exe`.
    if (!hook::IsHostExecutable(L"RoboQuest-Win64-Shipping.exe")) return false;

    // Locate the host executable's `.text` section.
    uint8_t* textStart = nullptr;
    size_t   textSize  = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) return false;

    // Scan for `DetermineAxisValue` and `AAPlayerController::GetMoveInput` (which references the FName globals).
    uint8_t* target = hook::FindPattern(
        textStart, textSize, kDetermineAxisValueSig, sizeof(kDetermineAxisValueSig));
    uint8_t* getMove = hook::FindPatternMasked(
        textStart, textSize, kGetMoveInputSig, std::size(kGetMoveInputSig));
    if (!target || !getMove) return false;
    // Confirm 4 trailing bytes remain after `kGetMoveInputSig` for the `MoveRight` rel32 displacement.
    if (static_cast<size_t>((textStart + textSize) - getMove) < std::size(kGetMoveInputSig) + 4) {
        return false;
    }

    // Decode the RIP-relative addresses of the `MoveRight` (+0x44) and `MoveForward` (+0x17) FName globals.
    g_moveRightId   = hook::ResolveRel32As<const uint32_t*>(getMove + 0x44);
    g_moveForwardId = hook::ResolveRel32As<const uint32_t*>(getMove + 0x17);

    // Install a 20-byte inline trampoline on `UPlayerInput::DetermineAxisValue`.
    void* tramp = nullptr;
    if (!hook::InstallInlineHook(
            target, 20, reinterpret_cast<void*>(&HookDetermineAxisValue), &tramp)) {
        return false;
    }

    g_origDetermineAxisValue = reinterpret_cast<DetermineAxisValueFn>(tramp);
    return true;
}

} // namespace mod::game
