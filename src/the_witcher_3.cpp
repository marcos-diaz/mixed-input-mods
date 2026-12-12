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

// float __fastcall CInputManager::GetFakeAxisValue(CInputManager* this, const uint32_t* actionCName)
using GetFakeAxisFn = float(__fastcall*)(void* inputMgr, const uint32_t* actionCName);

GetFakeAxisFn    g_origGetFakeAxis = nullptr;
const uint32_t*  g_pCNameAxisLeftX = nullptr;
const uint32_t*  g_pCNameAxisLeftY = nullptr;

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

// Reads a 32-bit RIP-relative displacement at `dispAddr` and resolves the target pointer.
const uint32_t* ResolveRipRelU32(const uint8_t* dispAddr) {
    int32_t disp = 0;
    std::memcpy(&disp, dispAddr, sizeof(disp));
    return reinterpret_cast<const uint32_t*>(dispAddr + 4 + disp);
}

// Replicates FUN_142418b00's active-context (+0x60) and ignored-action (+0xa4) guards
// directly so analog movement works even before the first digital WASD keypress (when
// CInputManager's lazy `m_fakeAxisEntries` array at +0xc8 has not been populated yet).
bool IsAxisActionAllowed(const uint8_t* inputMgr, uint32_t actionName) {
    const auto* curCtx = *reinterpret_cast<const uint8_t* const*>(inputMgr + 0x60);
    const auto* ctxBegin = *reinterpret_cast<const uint8_t* const*>(inputMgr + 0x68);
    const uint32_t ctxCount = *reinterpret_cast<const uint32_t*>(inputMgr + 0x70);
    const uint8_t* ctxEnd = ctxBegin + static_cast<size_t>(ctxCount) * 0x28;
    if (!curCtx || curCtx == ctxEnd) {
        return false;
    }

    // Active context SInputAction table: unaligned ptr at +0x04, count at +0x0c, stride 0x20.
    uint64_t actionsAddr = 0;
    std::memcpy(&actionsAddr, curCtx + 0x04, sizeof(actionsAddr));
    const uint32_t actionsCount = *reinterpret_cast<const uint32_t*>(curCtx + 0x0c);
    const auto* actions = reinterpret_cast<const uint8_t*>(actionsAddr);
    if (!actions || actionsCount == 0) {
        return false;
    }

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

    // Ignored action list (`IgnoreGameInput`): unaligned ptr at +0xa4, count at +0xac.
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

// Detour for CInputManager::GetFakeAxisValue (FUN_142418b00).
// Invoked by both WitcherScript and C++ GetActionValue whenever the game is in PC
// (Keyboard/Mouse) mode and queries GI_AxisLeftX (+Right) or GI_AxisLeftY (+Forward).
// Polls the DirectInput left stick and returns the corresponding float when deflected.
float __fastcall HookGetFakeAxisValue(void* inputMgr, const uint32_t* actionCName) {
    const float origVal = g_origGetFakeAxis(inputMgr, actionCName);

    if (!inputMgr || !actionCName || !g_pCNameAxisLeftX || !g_pCNameAxisLeftY) {
        return origVal;
    }

    const uint32_t name = *actionCName;
    const bool isX = (name == *g_pCNameAxisLeftX);
    const bool isY = !isX && (name == *g_pCNameAxisLeftY);
    if (!isX && !isY) {
        return origVal;
    }

    float stickX = 0.0f, stickY = 0.0f;
    if (!directinput::PollLeftStick(stickX, stickY)) {
        return origVal;
    }

    if (!IsAxisActionAllowed(static_cast<const uint8_t*>(inputMgr), name)) {
        return 0.0f;
    }

    return isX ? stickX : stickY;
}

} // namespace

// Installs The Witcher 3 MKB movement-axis hook during DLL startup.
// Verifies the host executable is `witcher3.exe`, locates its `.text` section,
// resolves GI_AxisLeftX / GI_AxisLeftY CName globals from FUN_14241e6e0, scans for
// FUN_142418b00, and installs a 16-byte inline trampoline to `HookGetFakeAxisValue`.
bool Install() {
    if (!hook::IsHostExecutable(L"witcher3.exe")) {
        return false;
    }

    uint8_t* textStart = nullptr;
    size_t textSize = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) {
        return false;
    }

    uint8_t* getActionValue = hook::FindPattern(
        textStart, textSize, kGetActionValueSig, sizeof(kGetActionValueSig));
    if (!getActionValue || getActionValue[0x1E] != 0x3B || getActionValue[0x1F] != 0x05) {
        return false;
    }

    uint8_t* target = hook::FindPattern(
        textStart, textSize, kGetFakeAxisSig, sizeof(kGetFakeAxisSig));
    if (!target) {
        return false;
    }

    g_pCNameAxisLeftX = ResolveRipRelU32(getActionValue + 0x18);
    g_pCNameAxisLeftY = ResolveRipRelU32(getActionValue + 0x20);

    void* tramp = nullptr;
    if (!hook::InstallInlineHook(target, 16, reinterpret_cast<void*>(&HookGetFakeAxisValue), &tramp)) {
        return false;
    }

    g_origGetFakeAxis = reinterpret_cast<GetFakeAxisFn>(tramp);
    return true;
}

} // namespace mod::game
