// Dying Light 2 (`DyingLightGame_x64_rwdi.exe` / `gamedll_ph_x64_rwdi.dll`, C-Engine) MKB
// movement-stick input hook. Waits for dynamically loaded `gamedll_ph_x64_rwdi.dll`, hooks
// `InputManager::GetActionValue`, and injects DirectInput8 left-stick axes into `_ACTION_FORWARD`,
// `_ACTION_BACKWARD`, `_ACTION_STRAFE_RIGHT`, and `_ACTION_STRAFE_LEFT` while in KBM mode.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <windows.h>
#include <cstdint>
#include <iterator>

namespace mod::game {
namespace {

// Engine signatures resolved from `gamedll_ph_x64_rwdi.dll`.
using GetActionValueFn = float(__fastcall*)(const uint8_t* mgr, int32_t actionId);
using CheckModifiersFn = uint8_t(__fastcall*)(const uint8_t* binding);
using RbTreeNextFn     = const uint8_t*(__fastcall*)(const uint8_t* node);

GetActionValueFn g_origGetActionValue = nullptr; // Trampoline to original `InputManager::GetActionValue`
CheckModifiersFn g_checkModifiers     = nullptr; // `InputBinding::CheckModifiers` helper
RbTreeNextFn     g_rbTreeNext         = nullptr; // Intrusive RB-tree in-order successor helper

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

// Walks `InputManager`'s binding RB-tree (`+0x108`) to confirm an unblocked KBM binding exists for `action`.
bool IsMovementActionAllowed(const uint8_t* mgr, int32_t action) {
    if (!mgr || !g_checkModifiers || !g_rbTreeNext) return false;

    // Lower-bound binary search over the intrusive RB-tree keyed by `int32_t actionId` at `node - 0x10`.
    const auto* node = *reinterpret_cast<const uint8_t* const*>(mgr + kMgrTreeRootOff);
    const uint8_t* it = nullptr;
    while (node) {
        if (*reinterpret_cast<const int32_t*>(node - 0x10) < action) {
            node = *reinterpret_cast<const uint8_t* const*>(node + 0x10); // right child
        } else {
            it   = node;
            node = *reinterpret_cast<const uint8_t* const*>(node);        // left child
        }
    }

    // Snapshot active input mode and the 4-element target-block refcount array.
    const int32_t activeMode  = *reinterpret_cast<const int32_t*>(mgr + kMgrActiveModeOff);
    const auto*   targetBlock = reinterpret_cast<const int32_t*>(mgr + kMgrTargetBlockOff);

    // Iterate all bindings matching `action` and check device, mode, block refcounts, and modifiers.
    for (; it && *reinterpret_cast<const int32_t*>(it - 0x10) == action; it = g_rbTreeNext(it)) {
        const auto* b = *reinterpret_cast<const uint8_t* const*>(it - 0x08);
        if (!b) continue;
        if (*reinterpret_cast<const int32_t*>(b + kBindActionOff) != action) continue;
        if (*reinterpret_cast<const int32_t*>(b + kBindBlockedOff) != 0) continue;

        // Accept only mouse (0) or keyboard (1) bindings so gamepad mode is never spoofed.
        const int32_t dev = *reinterpret_cast<const int32_t*>(b + kBindDeviceTypeOff);
        if (dev != 0 && dev != 1) continue;

        // Require the binding's mode filter to match `activeMode` (or `-1` wildcard).
        const int32_t mode = *reinterpret_cast<const int32_t*>(b + kBindModeOff);
        if (mode != activeMode && mode != -1) continue;

        // Reject bindings whose input target (HUD/Player/Module/System) is currently blocked.
        const uint32_t tgt = *reinterpret_cast<const uint32_t*>(b + kBindTargetOff);
        if (tgt >= 4 || targetBlock[tgt] != 0) continue;

        // Confirm any required modifier keys for this binding are satisfied.
        if (g_checkModifiers(b) != 0) return true;
    }
    return false;
}

// Detour for `InputManager::GetActionValue`; injects positive half-axis stick magnitudes for WASD actions.
float __fastcall HookGetActionValue(const uint8_t* mgr, int32_t actionId) {
    // Call the original first so WASD and all non-movement actions work untouched.
    const float ret = g_origGetActionValue(mgr, actionId);
    // Only inject when `InputManager` is in KBM mode (`activeDevice == 0`).
    if (!mgr || *reinterpret_cast<const int32_t*>(mgr + kMgrActiveDeviceOff) != 0) {
        return ret;
    }
    // Ignore non-movement action IDs before polling the controller.
    if (actionId < kActionForward || actionId > kActionStrafeLeft) {
        return ret;
    }

    // Poll the DirectInput left stick; preserve original WASD value if centered.
    float sx = 0.0f, sy = 0.0f;
    if (!directinput::PollLeftStick(sx, sy)) return ret;

    // Extract the positive half-axis corresponding to this movement action.
    float stickVal = 0.0f;
    switch (actionId) {
        case kActionForward:     stickVal = (sy > 0.0f) ?  sy : 0.0f; break;
        case kActionBackward:    stickVal = (sy < 0.0f) ? -sy : 0.0f; break;
        case kActionStrafeRight: stickVal = (sx > 0.0f) ?  sx : 0.0f; break;
        case kActionStrafeLeft:  stickVal = (sx < 0.0f) ? -sx : 0.0f; break;
        default: return ret;
    }

    // Keep the larger of WASD vs. stick (`max` merge) and gate on active unblocked KBM bindings.
    if (stickVal <= ret || !IsMovementActionAllowed(mgr, actionId)) {
        return ret;
    }
    return stickVal;
}

// Deferred worker thread that waits for `gamedll_ph_x64_rwdi.dll` to load and installs the hook.
DWORD WINAPI InstallWorker(LPVOID) {
    for (uint32_t attempt = 0; attempt < 1200; ++attempt) {
        uint8_t* textStart = nullptr;
        size_t   textSize  = 0;
        if (hook::GetModuleSection(L"gamedll_ph_x64_rwdi.dll", ".text", &textStart, &textSize)) {
            // Locate both the function prologue and its internal `CheckModifiers`/`RbTreeNext` call sites.
            uint8_t* target = hook::FindPattern(
                textStart, textSize, kGetActionValueSig, sizeof(kGetActionValueSig));
            uint8_t* calls = hook::FindPatternMasked(
                textStart, textSize, kCallSitesSig, std::size(kCallSitesSig));
            // Verify both signatures belong to the same function (`calls - 0xE2 == target`) with trailing rel32 room.
            if (target && calls &&
                calls >= textStart + 0xE2 &&
                static_cast<size_t>((textStart + textSize) - calls) >= std::size(kCallSitesSig) + 4 &&
                calls - 0xE2 == target) {
                // Decode the two helper call targets before installing the inline hook.
                g_checkModifiers = hook::ResolveRel32As<CheckModifiersFn>(target + 0xE6);
                g_rbTreeNext     = hook::ResolveRel32As<RbTreeNextFn>(target + 0xFE);

                // Install a 15-byte inline trampoline on `InputManager::GetActionValue`.
                void* tramp = nullptr;
                if (hook::InstallInlineHook(
                        target, 15, reinterpret_cast<void*>(&HookGetActionValue), &tramp)) {
                    g_origGetActionValue = reinterpret_cast<GetActionValueFn>(tramp);
                }
                return 0;
            }
        }
        Sleep(50);
    }
    return 0;
}

} // namespace

// Verifies the host executable and spawns the deferred hook installer thread.
bool Install() {
    if (!hook::IsHostExecutable(L"DyingLightGame_x64_rwdi.exe")) return false;

    // `gamedll_ph_x64_rwdi.dll` is loaded after `DllMain`, so hook asynchronously on a worker thread.
    HANDLE hThread = CreateThread(nullptr, 0, &InstallWorker, nullptr, 0, nullptr);
    if (!hThread) return false;
    CloseHandle(hThread);
    return true;
}

} // namespace mod::game
