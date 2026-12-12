// Control (`Control_DX12.exe`, Northlight Engine) MKB movement-axis input hook.
// Hooks the `input::InputManager::readRawAnalog` IAT slot (called only by `FUN_140393650`
// for movement actions 4 = X and 5 = Y) and injects DirectInput8 left-stick axes while
// gating on `isPlayerControlEnabled`, `!isMenuOn`, and `!isConversationOn`.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>
#include <iterator>

namespace mod::game {
namespace {

using ReadRawAnalogFn = float(__fastcall*)(void* inputMgr, uint32_t actionId, uint8_t rawFlag);
using InputStateFn    = uint8_t(__fastcall*)(void* inputMgr);

// Movement action IDs passed to `input::InputManager::readRawAnalog(mgr, actionId, false)`
// in `FUN_140393650` (verified in `FUN_140388ed0`, `FUN_140389b90`, `FUN_140389f90`, `FUN_14038a130`).
constexpr uint32_t kActionMoveX = 4; // +1.0f = Right,   -1.0f = Left
constexpr uint32_t kActionMoveY = 5; // +1.0f = Forward, -1.0f = Backward

ReadRawAnalogFn      g_origReadRawAnalog   = nullptr;
InputStateFn const*  g_isMenuOnSlot        = nullptr;
InputStateFn const*  g_isConversationSlot  = nullptr;
InputStateFn const*  g_isPlayerEnabledSlot = nullptr;

// Unique 32-byte prologue of `FUN_140393650` (populates `GameCharacterInputFrame`, RVA 0x393650),
// ending on `call qword ptr [rip + disp32]` (+0x20 rel32 -> `__imp_readRawAnalog` IAT slot).
constexpr int16_t kReadInputFrameSig[] = {
    0x40, 0x53,                                                 // push rbx
    0x48, 0x83, 0xEC, 0x60,                                     // sub rsp, 0x60
    0x48, 0x8B, 0x05, hook::kAny, hook::kAny, hook::kAny, hook::kAny, // mov rax, [__imp_sm_pInstance]
    0x48, 0x8B, 0xDA,                                           // mov rbx, rdx
    0x44, 0x89, 0x42, 0x10,                                     // mov [rdx+0x10], r8d
    0x45, 0x33, 0xC0,                                           // xor r8d, r8d
    0x48, 0x8B, 0x08,                                           // mov rcx, [rax]
    0x41, 0x8D, 0x50, 0x04,                                     // lea edx, [r8+4]
    0xFF, 0x15                                                  // call [__imp_readRawAnalog]
};

// Unique 47-byte sequence in `FUN_140396380` (RVA 0x396443) spanning `call [__imp_isMenuOn]`
// (+0x0C rel32) and `call [__imp_isConversationOn]` (+0x20 rel32).
constexpr int16_t kMenuConvGateSig[] = {
    0x48, 0x8B, 0x05, hook::kAny, hook::kAny, hook::kAny, hook::kAny, // mov rax, [__imp_sm_pInstance]
    0x48, 0x8B, 0x08,                                           // mov rcx, [rax]
    0xFF, 0x15, hook::kAny, hook::kAny, hook::kAny, hook::kAny, // call [__imp_isMenuOn]
    0x84, 0xC0,                                                 // test al, al
    0x75, 0x24,                                                 // jnz +0x24
    0x48, 0x8B, 0x05, hook::kAny, hook::kAny, hook::kAny, hook::kAny, // mov rax, [__imp_sm_pInstance]
    0x48, 0x8B, 0x08,                                           // mov rcx, [rax]
    0xFF, 0x15, hook::kAny, hook::kAny, hook::kAny, hook::kAny, // call [__imp_isConversationOn]
    0x84, 0xC0,                                                 // test al, al
    0x75, 0x10,                                                 // jnz +0x10
    0x48, 0x8B, 0x8F, 0x30, 0x02, 0x00, 0x00                    // mov rcx, [rdi+0x230]
};

// Unique 42-byte sequence in `FUN_1405f5be0` (RVA 0x5F5FA2) containing
// `call [__imp_isPlayerControlEnabled]` (+0x1B rel32).
constexpr int16_t kPlayerCtrlGateSig[] = {
    0x80, 0xB8, 0x38, 0x4B, 0x02, 0x00, 0x00,                   // cmp byte ptr [rax+0x24b38], 0
    0x74, 0x31,                                                 // jz +0x31
    0x48, 0x83, 0x3B, 0x00,                                     // cmp qword ptr [rbx], 0
    0x75, 0x14,                                                 // jnz +0x14
    0x48, 0x8B, 0x05, hook::kAny, hook::kAny, hook::kAny, hook::kAny, // mov rax, [__imp_sm_pInstance]
    0x48, 0x8B, 0x08,                                           // mov rcx, [rax]
    0xFF, 0x15, hook::kAny, hook::kAny, hook::kAny, hook::kAny, // call [__imp_isPlayerControlEnabled]
    0x84, 0xC0,                                                 // test al, al
    0x75, 0x17,                                                 // jnz +0x17
    0x48, 0x8B, 0x8E, 0x80, 0x01, 0x00, 0x00                    // mov rcx, [rsi+0x180]
};

bool IsMovementAllowed(void* mgr) {
    if (!mgr || !g_isMenuOnSlot || !g_isConversationSlot || !g_isPlayerEnabledSlot) {
        return false;
    }
    const InputStateFn isMenuOn        = *g_isMenuOnSlot;
    const InputStateFn isConversation  = *g_isConversationSlot;
    const InputStateFn isPlayerEnabled = *g_isPlayerEnabledSlot;
    if (!isMenuOn || !isConversation || !isPlayerEnabled) return false;

    return isPlayerEnabled(mgr) != 0 && isMenuOn(mgr) == 0 && isConversation(mgr) == 0;
}

float __fastcall HookReadRawAnalog(void* mgr, uint32_t actionId, uint8_t rawFlag) {
    const float ret = g_origReadRawAnalog(mgr, actionId, rawFlag);
    if (!mgr || (actionId != kActionMoveX && actionId != kActionMoveY)) {
        return ret;
    }

    float sx = 0.0f, sy = 0.0f;
    if (!directinput::PollLeftStickClamped(sx, sy) || !IsMovementAllowed(mgr)) {
        return ret;
    }

    return (actionId == kActionMoveX) ? sx : sy;
}

} // namespace

bool Install() {
    if (!hook::IsHostExecutable(L"Control_DX12.exe")) return false;

    uint8_t* textStart = nullptr;
    size_t   textSize  = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) return false;

    uint8_t* readFrame = hook::FindPatternMasked(
        textStart, textSize, kReadInputFrameSig, std::size(kReadInputFrameSig));
    uint8_t* menuConv = hook::FindPatternMasked(
        textStart, textSize, kMenuConvGateSig, std::size(kMenuConvGateSig));
    uint8_t* playerCtrl = hook::FindPatternMasked(
        textStart, textSize, kPlayerCtrlGateSig, std::size(kPlayerCtrlGateSig));
    if (!readFrame || !menuConv || !playerCtrl) return false;

    if (static_cast<size_t>((textStart + textSize) - readFrame) < std::size(kReadInputFrameSig) + 4) {
        return false;
    }

    auto* readRawSlot = hook::ResolveRel32As<void* volatile*>(readFrame + 0x20);
    if (!hook::IsReadableRegion(const_cast<void**>(readRawSlot), sizeof(void*))) {
        return false;
    }

    void* origReadRaw = *readRawSlot;
    if (!origReadRaw) return false;

    g_origReadRawAnalog   = reinterpret_cast<ReadRawAnalogFn>(origReadRaw);
    g_isMenuOnSlot        = hook::ResolveRel32As<InputStateFn const*>(menuConv + 0x0C);
    g_isConversationSlot  = hook::ResolveRel32As<InputStateFn const*>(menuConv + 0x20);
    g_isPlayerEnabledSlot = hook::ResolveRel32As<InputStateFn const*>(playerCtrl + 0x1B);

    return hook::PatchPointerSlot(
        readRawSlot, origReadRaw, reinterpret_cast<void*>(&HookReadRawAnalog));
}

} // namespace mod::game
