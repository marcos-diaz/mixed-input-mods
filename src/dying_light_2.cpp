// Dying Light 2 (`DyingLightGame_x64_rwdi.exe` / `gamedll_ph_x64_rwdi.dll`, C-Engine) MKB
// movement-stick input hook. Waits for dynamically loaded `gamedll_ph_x64_rwdi.dll`, hooks
// `InputManager::GetActionValue`, and injects DirectInput8 left-stick axes into `_ACTION_FORWARD`,
// `_ACTION_BACKWARD`, `_ACTION_STRAFE_RIGHT`, and `_ACTION_STRAFE_LEFT` while in KBM mode.

#include "headers/game.h"
#include "headers/hook.h"
#include "headers/spec.h"

#include <cstdint>
#include <iterator>

namespace mod::game {
namespace {

using CheckModifiersFn = uint8_t(__fastcall*)(const uint8_t* binding);
using RbTreeNextFn     = const uint8_t*(__fastcall*)(const uint8_t* node);

// Movement `EGameActions` enum IDs (verified in `engine_x64_rwdi.dll` & `PlayerDI::GetMoveInput`).
constexpr int32_t kActionForward     = 0x62; // _ACTION_FORWARD      (+Z)
constexpr int32_t kActionBackward    = 0x63; // _ACTION_BACKWARD     (-Z)
constexpr int32_t kActionStrafeRight = 0x64; // _ACTION_STRAFE_RIGHT (-X)
constexpr int32_t kActionStrafeLeft  = 0x65; // _ACTION_STRAFE_LEFT  (+X)

// `InputManager` field offsets (verified from `InputManager::GetActionValue` & `BlockInputTargets`).
constexpr size_t kMgrTreeRootOff     = 0x108; // const uint8_t* RB-tree root
constexpr size_t kMgrActiveDeviceOff = 0x168; // int32_t: 0 = KBM, 1 = Gamepad
constexpr size_t kMgrTargetBlockOff  = 0x180; // int32_t[4] target block refcounts (HUD/Player/Module/System)
constexpr size_t kMgrActiveModeOff   = 0x198; // int32_t active mode filter

// `InputBinding` field offsets (size 0x68).
constexpr size_t kBindActionOff     = 0x00; // int32_t actionId
constexpr size_t kBindDeviceTypeOff = 0x04; // int32_t: 0 = mouse, 1 = keyboard, 2 = gamepad
constexpr size_t kBindTargetOff     = 0x08; // int32_t inputTarget (0..3)
constexpr size_t kBindModeOff       = 0x4C; // int32_t mode filter (-1 = any)
constexpr size_t kBindBlockedOff    = 0x50; // int32_t per-action block refcount

// Unique 43-byte prologue of `InputManager::GetActionValue` in `gamedll_ph_x64_rwdi.dll`
// (.text RVA 0x1F1E850). First 3 stolen instructions (15 bytes) contain zero RIP-relative operands:
//   48 89 5C 24 10   mov [rsp+0x10], rbx
//   48 89 6C 24 18   mov [rsp+0x18], rbp
//   48 89 74 24 20   mov [rsp+0x20], rsi
constexpr uint8_t kGetActionValueSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x10,
    0x48, 0x89, 0x6C, 0x24, 0x18,
    0x48, 0x89, 0x74, 0x24, 0x20,
    0x41, 0x56,
    0x48, 0x83, 0xEC, 0x30,
    0x48, 0x8B, 0x81, 0x08, 0x01, 0x00, 0x00,
    0x33, 0xDB,
    0x0F, 0x29, 0x74, 0x24, 0x20,
    0x8B, 0xF2,
    0x4C, 0x8B, 0xF1,
    0x0F, 0x57, 0xF6
};

// Unique 28-byte sequence at `InputManager::GetActionValue + 0xE2` (.text RVA 0x1F1E932)
// spanning `call CheckModifiers` (+0xE6 rel32) and ending on `call RbTreeNext` (+0xFE rel32).
constexpr int16_t kCallSitesSig[] = {
    0x48, 0x8B, 0xCF, 0xE8, hook::kAny, hook::kAny, hook::kAny, hook::kAny,
    0x84, 0xC0, 0x74, 0x0C,
    0xF3, 0x0F, 0x10, 0x47, 0x20,
    0xF3, 0x0F, 0x5F, 0xC6,
    0x0F, 0x28, 0xF0,
    0x48, 0x8B, 0xCB, 0xE8
};

/// Walks `InputManager`'s binding RB-tree (`+0x108`) for `action` and confirms an unblocked,
/// active KBM binding exists whose input target is not blocked (menus, pause, cutscenes).
///
/// Why this cannot be pure `GameSpec`: performs a lower-bound binary search over an intrusive
/// red-black tree, iterates matching nodes via the game's resolved `RbTreeNext` helper, checks
/// multi-field binding/target refcount guards, and calls `CheckModifiers(b)` per binding —
/// looping tree traversal and per-node game helper calls that `GameSpec` intentionally omits.
bool IsMovementActionAllowed(
    const spec::HookFrame& frame, const spec::ResolvedSyms& syms, uint32_t actionId) {
    const auto* mgr            = reinterpret_cast<const uint8_t*>(frame.Arg(0));
    auto        checkModifiers = reinterpret_cast<CheckModifiersFn>(syms.addr[2]);
    auto        rbTreeNext     = reinterpret_cast<RbTreeNextFn>(syms.addr[3]);
    if (!mgr || !checkModifiers || !rbTreeNext) return false;

    const auto action = static_cast<int32_t>(actionId);
    const auto* node = *reinterpret_cast<const uint8_t* const*>(mgr + kMgrTreeRootOff);
    const uint8_t* it = nullptr;
    while (node) {
        if (*reinterpret_cast<const int32_t*>(node - 0x10) < action) {
            node = *reinterpret_cast<const uint8_t* const*>(node + 0x10);
        } else {
            it   = node;
            node = *reinterpret_cast<const uint8_t* const*>(node);
        }
    }

    const int32_t activeMode  = *reinterpret_cast<const int32_t*>(mgr + kMgrActiveModeOff);
    const auto*   targetBlock = reinterpret_cast<const int32_t*>(mgr + kMgrTargetBlockOff);

    for (; it && *reinterpret_cast<const int32_t*>(it - 0x10) == action; it = rbTreeNext(it)) {
        const auto* b = *reinterpret_cast<const uint8_t* const*>(it - 0x08);
        if (!b) continue;
        if (*reinterpret_cast<const int32_t*>(b + kBindActionOff) != action) continue;
        if (*reinterpret_cast<const int32_t*>(b + kBindBlockedOff) != 0) continue;

        const int32_t dev = *reinterpret_cast<const int32_t*>(b + kBindDeviceTypeOff);
        if (dev != 0 && dev != 1) continue;

        const int32_t mode = *reinterpret_cast<const int32_t*>(b + kBindModeOff);
        if (mode != activeMode && mode != -1) continue;

        const uint32_t tgt = *reinterpret_cast<const uint32_t*>(b + kBindTargetOff);
        if (tgt >= 4 || targetBlock[tgt] != 0) continue;

        if (checkModifiers(b) != 0) return true;
    }
    return false;
}

constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName      = L"DyingLightGame_x64_rwdi.exe";
    s.deferred     = true;
    s.retryDelayMs = 50;
    s.maxRetries   = 1200;

    s.symbolCount = 4;
    s.symbols[0].kind       = SymKind::Pattern; // InputManager::GetActionValue
    s.symbols[0].moduleName = L"gamedll_ph_x64_rwdi.dll";
    s.symbols[0].pat        = kGetActionValueSig;
    s.symbols[0].patLen     = sizeof(kGetActionValueSig);

    s.symbols[1].kind         = SymKind::PatternMasked; // in-function call sites (+0xE2..+0xFD)
    s.symbols[1].moduleName   = L"gamedll_ph_x64_rwdi.dll";
    s.symbols[1].maskedPat    = kCallSitesSig;
    s.symbols[1].patLen       = std::size(kCallSitesSig);
    s.symbols[1].minTailBytes = 4;
    s.symbols[1].backOffset   = 0xE2;

    s.symbols[2].kind    = SymKind::Rel32From; // InputBinding::CheckModifiers
    s.symbols[2].baseSym = 1;
    s.symbols[2].offset  = 0xE6;

    s.symbols[3].kind    = SymKind::Rel32From; // RbTreeNext
    s.symbols[3].baseSym = 1;
    s.symbols[3].offset  = 0xFE;

    s.assertCount = 1;
    s.asserts[0]  = { AssertKind::Equal, 0, 1 }; // call sites belong to GetActionValue

    s.hookCount = 1;
    s.hooks[0].kind                     = HookKind::InlinePost;
    s.hooks[0].targetSym                = 0;
    s.hooks[0].patchLen                 = 15;
    s.hooks[0].nonNullArgs              = (1u << 0);
    s.hooks[0].filter.lhs               = Loc::Arg0;
    s.hooks[0].filter.deref             = true;
    s.hooks[0].filter.derefOffset       = kMgrActiveDeviceOff;
    s.hooks[0].filter.derefSize         = 4;
    s.hooks[0].filter.rhsConst          = 0; // 0 = KBM
    s.hooks[0].actionAxis.mode          = ActionAxisMode::HalfAxes4;
    s.hooks[0].actionAxis.actionLoc     = Loc::Arg1;
    s.hooks[0].actionAxis.ids[0]        = static_cast<uint32_t>(kActionForward);
    s.hooks[0].actionAxis.ids[1]        = static_cast<uint32_t>(kActionBackward);
    s.hooks[0].actionAxis.ids[2]        = static_cast<uint32_t>(kActionStrafeRight);
    s.hooks[0].actionAxis.ids[3]        = static_cast<uint32_t>(kActionStrafeLeft);
    s.hooks[0].actionAxis.merge         = ReturnMerge::Max;
    s.hooks[0].actionAxis.zeroIfBlocked = false;
    s.hooks[0].actionAxis.isAllowed     = &IsMovementActionAllowed;
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
