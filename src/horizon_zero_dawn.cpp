// Horizon Zero Dawn Remastered (`HorizonZeroDawnRemastered.exe`, Decima / Nixxes) MKB input hook.
// Hooks FUN_14014c460 (MKB poll) to inject DirectInput left-stick X/Y floats into `outState[0..1]`,
// and guards the KBM WASD overwrite branches in FUN_140b4b760 (on-foot) and FUN_140f17d40 (mount)
// so non-zero analog stick vectors returned by FUN_141165ef0 are preserved while WASD still works.

#include "headers/game.h"
#include "headers/spec.h"

#include <cstdint>

namespace mod::game {
namespace {

// Unique 26-byte prologue of FUN_14014c460 in HorizonZeroDawnRemastered.exe (.text RVA 0x14C460).
// First 3 instructions (15 bytes) contain no RIP-relative operands:
//   48 89 5C 24 08    mov [rsp+0x8], rbx
//   48 89 6C 24 10    mov [rsp+0x10], rbp
//   48 89 74 24 18    mov [rsp+0x18], rsi
constexpr uint8_t kMkbPollSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
    0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x50, 0xC5, 0xF8, 0x29, 0x74,
    0x24, 0x40
};

// Unique 19-byte KBM WASD branch check in FUN_140b4b760 (SoldierJoystickController, RVA 0xB4B9B2):
//   0F B6 15 [rel32]  movzx edx, byte ptr [DAT_1499a5e4d]   (+0..+6, rel32 at +3)
//   C5 78 10 08       vmovups xmm9, xmmword ptr [rax]       (+7..+10, copyLen = 4)
//   84 D2             test dl, dl                           (+11..+12)
//   0F 84 A7 00 00 00 jz +0xA7 (skip WASD overwrite)        (+13..+18, rel32 at +15)
constexpr uint8_t kOnFootWasdSig[] = {
    0x0F, 0xB6, 0x15, 0x94, 0xA4, 0xE5, 0x08,
    0xC5, 0x78, 0x10, 0x08,
    0x84, 0xD2,
    0x0F, 0x84, 0xA7, 0x00, 0x00, 0x00
};

// Unique 23-byte KBM WASD branch check in FUN_140f17d40 (MountMovement, RVA 0xF1807B):
//   44 38 2D [rel32]  cmp byte ptr [DAT_1499a5e4d], r13b    (+0..+6, rel32 at +3)
//   C5 F8 10 00       vmovups xmm0, xmmword ptr [rax]       (+7..+10)
//   C5 F9 7F 44 24 20 vmovdqa xmmword ptr [rsp+0x20], xmm0  (+11..+16, copyLen = 10)
//   0F 84 E4 00 00 00 jz +0xE4 (skip WASD overwrite)        (+17..+22, rel32 at +19)
constexpr uint8_t kMountWasdSig[] = {
    0x44, 0x38, 0x2D, 0xCB, 0xDD, 0xA8, 0x08,
    0xC5, 0xF8, 0x10, 0x00,
    0xC5, 0xF9, 0x7F, 0x44, 0x24, 0x20,
    0x0F, 0x84, 0xE4, 0x00, 0x00, 0x00
};

// void __fastcall MkbPoll(void* nxInputImpl [Arg0], int deviceIndex [Arg1], uint8_t* outState [Arg2])
constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"HorizonZeroDawnRemastered.exe";

    s.symbolCount = 7;
    s.symbols[0].kind   = SymKind::Pattern;    // MkbPoll
    s.symbols[0].pat    = kMkbPollSig;
    s.symbols[0].patLen = sizeof(kMkbPollSig);

    s.symbols[1].kind   = SymKind::Pattern;    // on-foot WASD branch
    s.symbols[1].pat    = kOnFootWasdSig;
    s.symbols[1].patLen = sizeof(kOnFootWasdSig);

    s.symbols[2].kind   = SymKind::Pattern;    // mount WASD branch
    s.symbols[2].pat    = kMountWasdSig;
    s.symbols[2].patLen = sizeof(kMountWasdSig);

    s.symbols[3] = { SymKind::Rel32From };     // g_IsMKBActive (from on-foot)
    s.symbols[3].baseSym = 1;
    s.symbols[3].offset  = 3;

    s.symbols[4] = { SymKind::Rel32From };     // g_IsMKBActive (from mount)
    s.symbols[4].baseSym = 2;
    s.symbols[4].offset  = 3;

    s.symbols[5] = { SymKind::Rel32From };     // on-foot skipAddr
    s.symbols[5].baseSym = 1;
    s.symbols[5].offset  = 15;

    s.symbols[6] = { SymKind::Rel32From };     // mount skipAddr
    s.symbols[6].baseSym = 2;
    s.symbols[6].offset  = 19;

    s.assertCount = 1;
    s.asserts[0]  = { AssertKind::Equal, 3, 4 }; // both sites reference the same g_IsMKBActive

    s.hookCount = 3;
    s.hooks[0].kind       = HookKind::InlinePost;
    s.hooks[0].targetSym  = 0;
    s.hooks[0].patchLen   = 15;
    s.hooks[0].filter     = { Loc::Arg1, false, 0, 0, true }; // deviceIndex == 0
    s.hooks[0].writeCount = 2;
    s.hooks[0].writes[0]  = { WriteOp::Kind::StoreF32, Loc::Arg2, 0x0, ValSrc::StickX, 0 };
    s.hooks[0].writes[1]  = { WriteOp::Kind::StoreF32, Loc::Arg2, 0x4, ValSrc::StickY, 0 };

    s.hooks[1].kind      = HookKind::MidBranchGuard;
    s.hooks[1].targetSym = 1;
    s.hooks[1].patchLen  = sizeof(kOnFootWasdSig);
    s.hooks[1].midGuard  = { 7, 4, 5, 3, Gpr::Rax, false, Gpr::R13 };

    s.hooks[2].kind      = HookKind::MidBranchGuard;
    s.hooks[2].targetSym = 2;
    s.hooks[2].patchLen  = sizeof(kMountWasdSig);
    s.hooks[2].midGuard  = { 7, 10, 6, 4, Gpr::Rax, true, Gpr::R13 };
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
