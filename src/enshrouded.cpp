// Enshrouded (enshrouded.exe) MKB movement-stick input hook.
// Hooks FUN_1402499a0 (which inlines the movement-stick evaluator) and injects
// DirectInput left-stick X/Y floats into playerInput (+0x2B8 / +0x2BC) without
// switching the game out of KeyboardMouse mode.

#include "headers/game.h"
#include "headers/spec.h"

#include <cstdint>

namespace mod::game {
namespace {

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

// void __fastcall UpdateInput(uint8_t* playerInput [Arg0], ..., void* inputMapper [Arg4],
//                             ..., int32_t passIndex [Arg7], ...)
constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"enshrouded.exe";

    s.symbolCount = 2;
    s.symbols[0].kind         = SymKind::Pattern;
    s.symbols[0].pat          = kUpdateInputSig;
    s.symbols[0].patLen       = sizeof(kUpdateInputSig);
    s.symbols[0].minTailBytes = 4;

    s.symbols[1].kind    = SymKind::Rel32From; // FUN_140ec5750 (IsInputBlocked)
    s.symbols[1].baseSym = 0;
    s.symbols[1].offset  = sizeof(kUpdateInputSig);

    s.hookCount = 1;
    s.hooks[0].kind       = HookKind::InlinePost;
    s.hooks[0].targetSym  = 0;
    s.hooks[0].patchLen   = 15;
    s.hooks[0].preGate    = { true, 1, Loc::Arg4, true };       // IsInputBlocked(inputMapper) == 0
    s.hooks[0].filter     = { Loc::Arg7, false, 0, 0, true };   // passIndex == 0
    s.hooks[0].writeCount = 3;
    s.hooks[0].writes[0]  = { WriteOp::Kind::StoreF32, Loc::Arg0, 0x2B8, ValSrc::StickX, 0 };
    s.hooks[0].writes[1]  = { WriteOp::Kind::StoreF32, Loc::Arg0, 0x2BC, ValSrc::StickY, 0 };
    s.hooks[0].writes[2]  = { WriteOp::Kind::StoreU8,  Loc::Arg0, 0x2C0, ValSrc::Const,  0 };
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
