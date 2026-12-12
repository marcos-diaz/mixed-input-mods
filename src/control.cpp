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

// Engine function signatures imported from `input_rmdwin10_f.dll`.
using ReadRawAnalogFn = float(__fastcall*)(void* inputMgr, uint32_t actionId, uint8_t rawFlag);
using InputStateFn    = uint8_t(__fastcall*)(void* inputMgr);

// Movement action IDs passed to `input::InputManager::readRawAnalog(mgr, actionId, false)`
// in `FUN_140393650` (verified in `FUN_140388ed0`, `FUN_140389b90`, `FUN_140389f90`, `FUN_14038a130`).
constexpr uint32_t kActionMoveX = 4; // +1.0f = Right,   -1.0f = Left
constexpr uint32_t kActionMoveY = 5; // +1.0f = Forward, -1.0f = Backward

ReadRawAnalogFn      g_origReadRawAnalog   = nullptr; // Original `InputManager::readRawAnalog` before IAT swap
InputStateFn const*  g_isMenuOnSlot        = nullptr; // IAT slot for `InputManager::isMenuOn`
InputStateFn const*  g_isConversationSlot  = nullptr; // IAT slot for `InputManager::isConversationOn`
InputStateFn const*  g_isPlayerEnabledSlot = nullptr; // IAT slot for `InputManager::isPlayerControlEnabled`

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

// Returns true only during active gameplay (control enabled, not in menus or dialogue).
bool IsMovementAllowed(void* mgr) {
    // Bail out if InputManager or any gate IAT slot failed to resolve.
    if (!mgr || !g_isMenuOnSlot || !g_isConversationSlot || !g_isPlayerEnabledSlot) {
        return false;
    }
    // Dereference live function pointers from the IAT slots.
    const InputStateFn isMenuOn        = *g_isMenuOnSlot;
    const InputStateFn isConversation  = *g_isConversationSlot;
    const InputStateFn isPlayerEnabled = *g_isPlayerEnabledSlot;
    // Guard against unresolved imports before calling into the engine.
    if (!isMenuOn || !isConversation || !isPlayerEnabled) return false;

    // Allow stick movement only when player control is active and neither menu nor dialogue is open.
    return isPlayerEnabled(mgr) != 0 && isMenuOn(mgr) == 0 && isConversation(mgr) == 0;
}

// IAT detour for `InputManager::readRawAnalog`; replaces X/Y movement axes with DirectInput stick values.
float __fastcall HookReadRawAnalog(void* mgr, uint32_t actionId, uint8_t rawFlag) {
    // Always invoke the original first so engine input state and KBM mode stay intact.
    const float ret = g_origReadRawAnalog(mgr, actionId, rawFlag);
    // Ignore non-movement actions (and null managers) without polling the controller.
    if (!mgr || (actionId != kActionMoveX && actionId != kActionMoveY)) {
        return ret;
    }

    // Poll the left stick clamped to a unit circle; fall back to WASD (`ret`) if centered or blocked.
    float sx = 0.0f, sy = 0.0f;
    if (!directinput::PollLeftStickClamped(sx, sy) || !IsMovementAllowed(mgr)) {
        return ret;
    }

    // Return the requested analog axis (`kActionMoveX` -> X, `kActionMoveY` -> Y).
    return (actionId == kActionMoveX) ? sx : sy;
}

} // namespace

// Resolves `Control_DX12.exe` IAT slots and atomically swaps `readRawAnalog` to `HookReadRawAnalog`.
bool Install() {
    // Ensure we are injected into `Control_DX12.exe` (skip launchers or unrelated host processes).
    if (!hook::IsHostExecutable(L"Control_DX12.exe")) return false;

    // Locate the host executable's `.text` section to scan for call-site signatures.
    uint8_t* textStart = nullptr;
    size_t   textSize  = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) return false;

    // Locate the `readRawAnalog`, menu/conversation gate, and player-control gate call sites.
    uint8_t* readFrame = hook::FindPatternMasked(
        textStart, textSize, kReadInputFrameSig, std::size(kReadInputFrameSig));
    uint8_t* menuConv = hook::FindPatternMasked(
        textStart, textSize, kMenuConvGateSig, std::size(kMenuConvGateSig));
    uint8_t* playerCtrl = hook::FindPatternMasked(
        textStart, textSize, kPlayerCtrlGateSig, std::size(kPlayerCtrlGateSig));
    if (!readFrame || !menuConv || !playerCtrl) return false;

    // Confirm 4 trailing bytes exist after `kReadInputFrameSig` for its trailing `rel32` displacement.
    if (static_cast<size_t>((textStart + textSize) - readFrame) < std::size(kReadInputFrameSig) + 4) {
        return false;
    }

    // Decode the RIP-relative displacement at `+0x20` to obtain the `__imp_readRawAnalog` IAT slot.
    auto* readRawSlot = hook::ResolveRel32As<void* volatile*>(readFrame + 0x20);
    // Verify the IAT slot address is committed and readable before dereferencing it.
    if (!hook::IsReadableRegion(const_cast<void**>(readRawSlot), sizeof(void*))) {
        return false;
    }

    // Snapshot the original `readRawAnalog` function pointer currently stored in the IAT.
    void* origReadRaw = *readRawSlot;
    if (!origReadRaw) return false;

    // Save the original target and resolve the three state-gate IAT slots before patching.
    g_origReadRawAnalog   = reinterpret_cast<ReadRawAnalogFn>(origReadRaw);
    g_isMenuOnSlot        = hook::ResolveRel32As<InputStateFn const*>(menuConv + 0x0C);
    g_isConversationSlot  = hook::ResolveRel32As<InputStateFn const*>(menuConv + 0x20);
    g_isPlayerEnabledSlot = hook::ResolveRel32As<InputStateFn const*>(playerCtrl + 0x1B);

    // Atomically swap the IAT slot from `origReadRaw` to `HookReadRawAnalog`.
    return hook::PatchPointerSlot(
        readRawSlot, origReadRaw, reinterpret_cast<void*>(&HookReadRawAnalog));
}

} // namespace mod::game
