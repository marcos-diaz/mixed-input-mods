// Roboquest (RoboQuest-Win64-Shipping.exe, Unreal Engine 4.26) MKB movement-axis input hook.
// Hooks FUN_143404850 (UPlayerInput::DetermineAxisValue) and injects unit-circle-clamped
// DirectInput8 left-stick X/Y floats for the KBM `MoveRight` / `MoveForward` FName axes
// while the game is unpaused and the viewport is accepting game input (`!bIgnoreInput`).

#include "headers/game.h"
#include "headers/hook.h"
#include "headers/spec.h"

#include <cstdint>
#include <iterator>

namespace mod::game {
namespace {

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

/// Confirms the matched `FName` is initialized and unnumbered (`actionId != 0`, `Number == 0`),
/// then walks `UPlayerInput -> OuterPrivate (APlayerController, +0x20) -> Player (ULocalPlayer,
/// +0x298) -> ViewportClient (UGameViewportClient, +0x70)` to verify `!bIgnoreInput` (`+0x359`),
/// preventing movement injection during unpaused `FInputModeUIOnly` menus (title screen, perk
/// selector, basecamp upgrade/shop UI, settings).
///
/// Why this cannot be pure `GameSpec`: `GameSpec::FilterSpec` supports only a single scalar
/// dereference on one `Loc`, whereas UE4 requires validating the second 32-bit half of an 8-byte
/// `FName` (`Arg1 + 0x08`) and chasing a 3-hop nullable `UObject` pointer chain from `Arg0`
/// with a `RF_ClassDefaultObject` bitmask guard (`+0x08 & 0x10`) before testing `bIgnoreInput`.
bool IsGameViewportInputAllowed(
    const spec::HookFrame& frame, const spec::ResolvedSyms&, uint32_t actionId) {
    if (actionId == 0) return false;

    const auto* binding = reinterpret_cast<const uint8_t*>(frame.Arg(1));
    if (!binding || *reinterpret_cast<const uint32_t*>(binding + kBindingAxisNumberOff) != 0) {
        return false;
    }

    const auto* playerInput = reinterpret_cast<const uint8_t*>(frame.Arg(0));
    if (!playerInput || ((playerInput[kUObjectFlagsOff] & kRfClassDefaultObject) != 0)) {
        return false;
    }

    const auto* pc = *reinterpret_cast<const uint8_t* const*>(playerInput + kUObjectOuterOff);
    if (!pc) return false;
    const auto* lp = *reinterpret_cast<const uint8_t* const*>(pc + kControllerPlayerOff);
    if (!lp) return false;
    const auto* vp = *reinterpret_cast<const uint8_t* const*>(lp + kLocalPlayerViewportOff);
    if (!vp) return false;

    return vp[kViewportIgnoreInputOff] == 0;
}

// float __fastcall DetermineAxisValue(UPlayerInput* this [Arg0],
//                                     FInputAxisBinding* axisBinding [Arg1],
//                                     bool bGamePaused [Arg2],
//                                     TArray<FKey>* keysToConsume [Arg3])
constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"RoboQuest-Win64-Shipping.exe";

    s.symbolCount = 4;
    s.symbols[0].kind   = SymKind::Pattern; // UPlayerInput::DetermineAxisValue
    s.symbols[0].pat    = kDetermineAxisValueSig;
    s.symbols[0].patLen = sizeof(kDetermineAxisValueSig);

    s.symbols[1].kind         = SymKind::PatternMasked; // AAPlayerController::GetMoveInput
    s.symbols[1].maskedPat    = kGetMoveInputSig;
    s.symbols[1].patLen       = std::size(kGetMoveInputSig);
    s.symbols[1].minTailBytes = 4;

    s.symbols[2].kind    = SymKind::Rel32From; // MoveRight FName global
    s.symbols[2].baseSym = 1;
    s.symbols[2].offset  = 0x44;

    s.symbols[3].kind    = SymKind::Rel32From; // MoveForward FName global
    s.symbols[3].baseSym = 1;
    s.symbols[3].offset  = 0x17;

    s.hookCount = 1;
    s.hooks[0].kind                     = HookKind::InlinePost;
    s.hooks[0].targetSym                = 0;
    s.hooks[0].patchLen                 = 20;
    s.hooks[0].nonNullArgs              = (1u << 0) | (1u << 1);
    s.hooks[0].filter                   = { Loc::Arg2, false, 0, 0, true }; // !bGamePaused
    s.hooks[0].clampCircle              = true;
    s.hooks[0].actionAxis.mode          = ActionAxisMode::SignedXY;
    s.hooks[0].actionAxis.actionLoc     = Loc::Arg1;
    s.hooks[0].actionAxis.derefAction   = true;
    s.hooks[0].actionAxis.derefOffset   = kBindingAxisNameOff;
    s.hooks[0].actionAxis.idsFromSyms   = true;
    s.hooks[0].actionAxis.ids[0]        = 2; // MoveRight   -> stickX
    s.hooks[0].actionAxis.ids[1]        = 3; // MoveForward -> stickY
    s.hooks[0].actionAxis.merge         = ReturnMerge::Replace;
    s.hooks[0].actionAxis.zeroIfBlocked = false;
    s.hooks[0].actionAxis.isAllowed     = &IsGameViewportInputAllowed;
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
