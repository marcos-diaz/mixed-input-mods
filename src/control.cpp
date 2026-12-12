// Control (`Control_DX12.exe`, Northlight Engine) MKB movement-axis input hook.
// Hooks the `input::InputManager::readRawAnalog` IAT slot (called only by `FUN_140393650`
// for movement actions 4 = X and 5 = Y) and injects DirectInput8 left-stick axes while
// gating on `isPlayerControlEnabled`, `!isMenuOn`, and `!isConversationOn`.

#include "headers/game.h"
#include "headers/hook.h"
#include "headers/spec.h"

#include <cstdint>
#include <iterator>

namespace mod::game {
namespace {

using InputStateFn = uint8_t(__fastcall*)(void* inputMgr);

// Movement action IDs passed to `input::InputManager::readRawAnalog(mgr, actionId, false)`
// in `FUN_140393650` (verified in `FUN_140388ed0`, `FUN_140389b90`, `FUN_140389f90`, `FUN_14038a130`).
constexpr uint32_t kActionMoveX = 4; // +1.0f = Right,   -1.0f = Left
constexpr uint32_t kActionMoveY = 5; // +1.0f = Forward, -1.0f = Backward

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

/// Verifies `InputManager::isPlayerControlEnabled(mgr) && !isMenuOn(mgr) && !isConversationOn(mgr)`
/// via their resolved IAT slots so stick input is ignored in menus, dialogue, and cutscenes.
///
/// Why this cannot be pure `GameSpec`: `PreGateSpec` supports only a single `uint8_t(void*)` gate
/// call, whereas Control exposes player-control-enabled, menu, and conversation states as three
/// separate `input_rmdwin10_f.dll` imports accessed through `Control_DX12.exe` IAT slots.
bool IsMovementAllowed(
    const spec::HookFrame& frame, const spec::ResolvedSyms& syms, uint32_t) {
    auto* mgr = reinterpret_cast<void*>(frame.Arg(0));
    if (!mgr || !syms.addr[4] || !syms.addr[5] || !syms.addr[7]) return false;

    auto isMenuOn        = *reinterpret_cast<InputStateFn const*>(syms.addr[4]);
    auto isConversation  = *reinterpret_cast<InputStateFn const*>(syms.addr[5]);
    auto isPlayerEnabled = *reinterpret_cast<InputStateFn const*>(syms.addr[7]);
    if (!isMenuOn || !isConversation || !isPlayerEnabled) return false;

    return isPlayerEnabled(mgr) != 0 && isMenuOn(mgr) == 0 && isConversation(mgr) == 0;
}

constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"Control_DX12.exe";

    s.symbolCount = 8;
    s.symbols[0].kind         = SymKind::PatternMasked; // FUN_140393650
    s.symbols[0].maskedPat    = kReadInputFrameSig;
    s.symbols[0].patLen       = std::size(kReadInputFrameSig);
    s.symbols[0].minTailBytes = 4;

    s.symbols[1].kind    = SymKind::Rel32From; // &__imp_readRawAnalog IAT slot
    s.symbols[1].baseSym = 0;
    s.symbols[1].offset  = 0x20;

    s.symbols[2].kind         = SymKind::DerefChain; // live InputManager::readRawAnalog
    s.symbols[2].baseSym      = 1;
    s.symbols[2].derefOffs[0] = 0;
    s.symbols[2].derefCount   = 1;

    s.symbols[3].kind      = SymKind::PatternMasked; // isMenuOn + isConversationOn call sites
    s.symbols[3].maskedPat = kMenuConvGateSig;
    s.symbols[3].patLen    = std::size(kMenuConvGateSig);

    s.symbols[4].kind    = SymKind::Rel32From; // &__imp_isMenuOn IAT slot
    s.symbols[4].baseSym = 3;
    s.symbols[4].offset  = 0x0C;

    s.symbols[5].kind    = SymKind::Rel32From; // &__imp_isConversationOn IAT slot
    s.symbols[5].baseSym = 3;
    s.symbols[5].offset  = 0x20;

    s.symbols[6].kind      = SymKind::PatternMasked; // isPlayerControlEnabled call site
    s.symbols[6].maskedPat = kPlayerCtrlGateSig;
    s.symbols[6].patLen    = std::size(kPlayerCtrlGateSig);

    s.symbols[7].kind    = SymKind::Rel32From; // &__imp_isPlayerControlEnabled IAT slot
    s.symbols[7].baseSym = 6;
    s.symbols[7].offset  = 0x1B;

    s.hookCount = 1;
    s.hooks[0].kind                     = HookKind::PointerSlotPost;
    s.hooks[0].targetSym                = 1;
    s.hooks[0].expectedSym              = 2;
    s.hooks[0].nonNullArgs              = (1u << 0);
    s.hooks[0].clampCircle              = true;
    s.hooks[0].actionAxis.mode          = ActionAxisMode::SignedXY;
    s.hooks[0].actionAxis.actionLoc     = Loc::Arg1;
    s.hooks[0].actionAxis.ids[0]        = kActionMoveX;
    s.hooks[0].actionAxis.ids[1]        = kActionMoveY;
    s.hooks[0].actionAxis.merge         = ReturnMerge::Replace;
    s.hooks[0].actionAxis.zeroIfBlocked = false;
    s.hooks[0].actionAxis.isAllowed     = &IsMovementAllowed;
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
