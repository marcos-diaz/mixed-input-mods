// Resident Evil 2 Remake (`re2.exe`, RE Engine DX12/RT) MKB movement-stick input hook.
// Hooks FUN_141b09af0 (app.ropeway.AnalogStick.update) and injects DirectInput left-stick
// X/Y floats exclusively on the Keyboard/Mouse LStick call site inside FUN_141bd9700
// (app.ropeway.InputUnit.update), keeping InputMode in KBM without affecting RStick mouse aim.

#include "headers/game.h"
#include "headers/spec.h"

#include <cstdint>

namespace mod::game {
namespace {

// Unique 32-byte prologue of FUN_141b09af0 (app.ropeway.AnalogStick.update) in re2.exe
// (.text RVA 0x1B09AF0). First 4 instructions (15 bytes) contain no RIP-relative operands:
//   48 89 5C 24 18          mov [rsp+0x18], rbx
//   57                      push rdi
//   48 83 EC 50             sub rsp, 0x50
//   F3 41 0F 10 00          movss xmm0, [r8]
constexpr uint8_t kAnalogStickUpdateSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83,
    0xEC, 0x50, 0xF3, 0x41, 0x0F, 0x10, 0x00, 0x48,
    0x8B, 0xDA, 0x0F, 0x28, 0x54, 0x24, 0x20, 0x48,
    0x8B, 0xF9, 0xF3, 0x41, 0x0F, 0x10, 0x48, 0x04
};

// Unique 30-byte sequence at FUN_141bd9700 + 0x500 (app.ropeway.InputUnit.update,
// .text RVA 0x1BD9C00) ending on the `call rel32` (0xE8) to AnalogStick.update for the
// Keyboard/Mouse LStick branch. Return address is `match + sizeof(sig) + 4` (RVA 0x1BD9C22).
constexpr uint8_t kKbLStickCallSig[] = {
    0xF3, 0x0F, 0x11, 0x44, 0x24, 0x48,
    0x66, 0x0F, 0x5A, 0xFB,
    0x48, 0x85, 0xD2,
    0x0F, 0x84, 0x8F, 0x02, 0x00, 0x00,
    0x4C, 0x8D, 0x4C, 0x24, 0x40,
    0x4C, 0x8D, 0x44, 0x24, 0x50,
    0xE8
};

// void __fastcall app.ropeway.AnalogStick.update(
//     void* vmCtx [Arg0], void* analogStick [Arg1], ViaVec2* axis [Arg2], ViaVec2* rawAxis [Arg3])
constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"re2.exe";

    s.symbolCount = 4;
    s.symbols[0].kind         = SymKind::Pattern;
    s.symbols[0].pat          = kAnalogStickUpdateSig;
    s.symbols[0].patLen       = sizeof(kAnalogStickUpdateSig);

    s.symbols[1].kind         = SymKind::Pattern;
    s.symbols[1].pat          = kKbLStickCallSig;
    s.symbols[1].patLen       = sizeof(kKbLStickCallSig);
    s.symbols[1].minTailBytes = 4;

    s.symbols[2].kind    = SymKind::Rel32From;  // resolved call target
    s.symbols[2].baseSym = 1;
    s.symbols[2].offset  = sizeof(kKbLStickCallSig);

    s.symbols[3].kind    = SymKind::OffsetFrom; // return address right after `call rel32`
    s.symbols[3].baseSym = 1;
    s.symbols[3].offset  = sizeof(kKbLStickCallSig) + 4;

    s.assertCount = 1;
    s.asserts[0]  = { AssertKind::Equal, 2, 0 }; // call target == AnalogStick.update

    s.hookCount = 1;
    s.hooks[0].kind        = HookKind::InlinePre;
    s.hooks[0].targetSym   = 0;
    s.hooks[0].patchLen    = 15;
    s.hooks[0].filter      = { Loc::RetAddr, true, 3, 0, false }; // return address == KBM LStick site
    s.hooks[0].nonNullArgs = (1u << 2) | (1u << 3);               // axis && rawAxis
    s.hooks[0].writeCount  = 2;
    s.hooks[0].writes[0]   = { WriteOp::Kind::SetArgPtr, Loc::Arg2, 0, ValSrc::StickVec2A, 0 };
    s.hooks[0].writes[1]   = { WriteOp::Kind::SetArgPtr, Loc::Arg3, 0, ValSrc::StickVec2B, 0 };
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
