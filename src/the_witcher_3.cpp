// The Witcher 3: Wild Hunt (witcher3.exe, Next-Gen DX12) MKB movement-axis input hook.
// Hooks FUN_142418b00 (CInputManager::GetFakeAxisValue) and injects DirectInput
// left-stick X/Y floats for GI_AxisLeftX / GI_AxisLeftY while the game remains in
// PC (Keyboard/Mouse) input mode (`m_lastUsedDevice == 1 || 2`).

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>
#include <cstring>

namespace mod::game {
namespace {

// `CInputManager::GetFakeAxisValue(this, actionCName)` signature.
using GetFakeAxisFn = float(__fastcall*)(void* inputMgr, const uint32_t* actionCName);

GetFakeAxisFn    g_origGetFakeAxis = nullptr; // Trampoline to original `CInputManager::GetFakeAxisValue`
const uint32_t*  g_pCNameAxisLeftX = nullptr; // Runtime CName global for `GI_AxisLeftX`
const uint32_t*  g_pCNameAxisLeftY = nullptr; // Runtime CName global for `GI_AxisLeftY`

// Unique 29-byte prologue of FUN_142418b00 (CInputManager::GetFakeAxisValue) in witcher3.exe
// (.text RVA 0x2418B00). First 3 instructions (16 bytes) contain no RIP-relative operands:
//   48 89 5C 24 08       mov [rsp+0x8], rbx
//   48 89 7C 24 10       mov [rsp+0x10], rdi
//   8B 81 D0 00 00 00    mov eax, [rcx+0xd0]
constexpr uint8_t kGetFakeAxisSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x7C,
    0x24, 0x10, 0x8B, 0x81, 0xD0, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0xDA, 0x4C, 0x8B, 0x89, 0xC8, 0x00,
    0x00, 0x00, 0x4C, 0x8B, 0xD9
};

// Unique 24-byte prefix of FUN_14241e6e0 (CInputManager::GetActionValue) in witcher3.exe
// (.text RVA 0x241E6E0), used to resolve the runtime CName globals for GI_AxisLeftX (+0x16)
// and GI_AxisLeftY (+0x1e) from its RIP-relative `cmp eax, [rip+disp32]` operands.
constexpr uint8_t kGetActionValueSig[] = {
    0x48, 0x83, 0xEC, 0x28, 0x8B, 0x81, 0x5C, 0x01,
    0x00, 0x00, 0x83, 0xF8, 0x01, 0x74, 0x05, 0x83,
    0xF8, 0x02, 0x75, 0x12, 0x8B, 0x02, 0x3B, 0x05
};

// Decodes a 32-bit RIP-relative displacement into a `const uint32_t*` global pointer.
const uint32_t* ResolveRipRelU32(const uint8_t* dispAddr) {
    int32_t disp = 0;
    std::memcpy(&disp, dispAddr, sizeof(disp));
    return reinterpret_cast<const uint32_t*>(dispAddr + 4 + disp);
}

// Replicates `GetFakeAxisValue`'s active-context (`+0x60`) and ignored-action (`+0xA4`) guards.
bool IsAxisActionAllowed(const uint8_t* inputMgr, uint32_t actionName) {
    // Verify `m_currentContext` (`+0x60`) is non-null and not equal to `m_contexts.end()`.
    const auto* curCtx = *reinterpret_cast<const uint8_t* const*>(inputMgr + 0x60);
    const auto* ctxBegin = *reinterpret_cast<const uint8_t* const*>(inputMgr + 0x68);
    const uint32_t ctxCount = *reinterpret_cast<const uint32_t*>(inputMgr + 0x70);
    const uint8_t* ctxEnd = ctxBegin + static_cast<size_t>(ctxCount) * 0x28;
    if (!curCtx || curCtx == ctxEnd) {
        return false;
    }

    // Read the active context's `SInputAction` table (unaligned ptr at +0x04, count at +0x0c, stride 0x20).
    uint64_t actionsAddr = 0;
    std::memcpy(&actionsAddr, curCtx + 0x04, sizeof(actionsAddr));
    const uint32_t actionsCount = *reinterpret_cast<const uint32_t*>(curCtx + 0x0c);
    const auto* actions = reinterpret_cast<const uint8_t*>(actionsAddr);
    if (!actions || actionsCount == 0) {
        return false;
    }

    // Confirm `actionName` is bound in the current gameplay context (blocks menus/dialogue/cutscenes).
    bool found = false;
    for (uint32_t i = 0; i < actionsCount; ++i) {
        if (*reinterpret_cast<const uint32_t*>(actions + static_cast<size_t>(i) * 0x20) == actionName) {
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }

    // Check `IgnoreGameInput` list (unaligned ptr at +0xa4, count at +0xac) for explicitly suppressed actions.
    uint64_t ignoredAddr = 0;
    std::memcpy(&ignoredAddr, inputMgr + 0xa4, sizeof(ignoredAddr));
    const uint32_t ignoredCount = *reinterpret_cast<const uint32_t*>(inputMgr + 0xac);
    const auto* ignored = reinterpret_cast<const uint32_t*>(ignoredAddr);
    for (uint32_t i = 0; ignored && i < ignoredCount; ++i) {
        if (ignored[i] == actionName) {
            return false;
        }
    }

    return true;
}

// Detour for `CInputManager::GetFakeAxisValue`; injects left-stick X/Y for `GI_AxisLeftX`/`GI_AxisLeftY`.
float __fastcall HookGetFakeAxisValue(void* inputMgr, const uint32_t* actionCName) {
    // Call the original first so WASD and non-movement fake axes work untouched.
    const float origVal = g_origGetFakeAxis(inputMgr, actionCName);

    if (!inputMgr || !actionCName || !g_pCNameAxisLeftX || !g_pCNameAxisLeftY) {
        return origVal;
    }

    // Filter to `GI_AxisLeftX` and `GI_AxisLeftY` before polling DirectInput.
    const uint32_t name = *actionCName;
    const bool isX = (name == *g_pCNameAxisLeftX);
    const bool isY = !isX && (name == *g_pCNameAxisLeftY);
    if (!isX && !isY) {
        return origVal;
    }

    // Poll the DirectInput left stick; preserve WASD (`origVal`) if centered.
    float stickX = 0.0f, stickY = 0.0f;
    if (!directinput::PollLeftStick(stickX, stickY)) {
        return origVal;
    }

    // Return 0.0f when the action is not allowed in the active context or is ignored.
    if (!IsAxisActionAllowed(static_cast<const uint8_t*>(inputMgr), name)) {
        return 0.0f;
    }

    return isX ? stickX : stickY;
}

} // namespace

// Resolves `GI_AxisLeftX`/`GI_AxisLeftY` CName globals and hooks `CInputManager::GetFakeAxisValue`.
bool Install() {
    // Verify we are loaded inside `witcher3.exe`.
    if (!hook::IsHostExecutable(L"witcher3.exe")) {
        return false;
    }

    // Locate the host executable's `.text` section.
    uint8_t* textStart = nullptr;
    size_t textSize = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) {
        return false;
    }

    // Locate `GetActionValue` and sanity-check the second `cmp eax, [rip+disp32]` (3B 05) at `+0x1E`.
    uint8_t* getActionValue = hook::FindPattern(
        textStart, textSize, kGetActionValueSig, sizeof(kGetActionValueSig));
    if (!getActionValue || getActionValue[0x1E] != 0x3B || getActionValue[0x1F] != 0x05) {
        return false;
    }

    // Locate `CInputManager::GetFakeAxisValue`.
    uint8_t* target = hook::FindPattern(
        textStart, textSize, kGetFakeAxisSig, sizeof(kGetFakeAxisSig));
    if (!target) {
        return false;
    }

    // Decode the runtime CName global pointers for `GI_AxisLeftX` (+0x18) and `GI_AxisLeftY` (+0x20).
    g_pCNameAxisLeftX = ResolveRipRelU32(getActionValue + 0x18);
    g_pCNameAxisLeftY = ResolveRipRelU32(getActionValue + 0x20);

    // Install a 16-byte inline trampoline on `CInputManager::GetFakeAxisValue`.
    void* tramp = nullptr;
    if (!hook::InstallInlineHook(target, 16, reinterpret_cast<void*>(&HookGetFakeAxisValue), &tramp)) {
        return false;
    }

    g_origGetFakeAxis = reinterpret_cast<GetFakeAxisFn>(tramp);
    return true;
}

} // namespace mod::game
