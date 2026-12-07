// PRAGMATA (`PRAGMATA.exe`, RE Engine) MKB movement-stick input hook.
// Patches only the runtime heap vtable slot (+0x78) of KeyboardKeyVec2Element.getValue
// (FUN_144fe0640) after TDB initialization — modifying zero bytes of `.xcode` — to inject
// DirectInput left-stick X/Y floats while keeping HID input/UI mode on Keyboard/Mouse.

#include "headers/game.h"
#include "headers/spec.h"

#include <cstdint>

namespace mod::game {
namespace {

// Unique 28-byte sequence in FUN_140c10900 (.xcode RVA 0xC10B86) ending on
// `cmp rax, [rip+disp32]` (48 3B 05) referencing `_DAT_14b94cd50`, the runtime
// RETypeDefinition* global for KeyboardKeyVec2Element in `.sdata`.
constexpr uint8_t kTypeDefRefSig[] = {
    0x49, 0x39, 0xC4, 0x0F, 0x83, 0x31, 0x02, 0x00,
    0x00, 0x4A, 0x8B, 0x54, 0xE3, 0x20, 0x48, 0x85,
    0xD2, 0x74, 0x2C, 0x48, 0x8B, 0x02, 0x48, 0x8B,
    0x00, 0x48, 0x3B, 0x05
};

// Unique 43-byte prologue of FUN_144fe0640 (KeyboardKeyVec2Element.getValue) in PRAGMATA.exe
// (.xcode RVA 0x4FE0640). Used to verify vtable slot +0x78 before swapping it.
constexpr uint8_t kGetValueSig[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x98,
    0x00, 0x00, 0x00, 0xC5, 0x78, 0x29, 0x84, 0x24,
    0x80, 0x00, 0x00, 0x00, 0xC5, 0xF8, 0x29, 0x7C,
    0x24, 0x70, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x60,
    0x49, 0x89, 0xCC
};

// ViaVec2* __fastcall KeyboardKeyVec2Element.getValue(
//     ViaVec2* out [Arg0], void* vmCtx [Arg1], void* self [Arg2], void* device [Arg3])
constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName      = L"PRAGMATA.exe";
    s.deferred     = true;
    s.retryDelayMs = 50;
    s.maxRetries   = 2400;

    s.symbolCount = 4;
    s.symbols[0].kind         = SymKind::Pattern;
    s.symbols[0].sectionName  = ".xcode";
    s.symbols[0].pat          = kTypeDefRefSig;
    s.symbols[0].patLen       = sizeof(kTypeDefRefSig);
    s.symbols[0].safeScan     = true;
    s.symbols[0].minTailBytes = 4;

    s.symbols[1].kind    = SymKind::Rel32From; // _DAT_14b94cd50 (RETypeDefinition**)
    s.symbols[1].baseSym = 0;
    s.symbols[1].offset  = sizeof(kTypeDefRefSig);

    s.symbols[2].kind        = SymKind::Pattern; // origGetValue
    s.symbols[2].sectionName = ".xcode";
    s.symbols[2].pat         = kGetValueSig;
    s.symbols[2].patLen      = sizeof(kGetValueSig);
    s.symbols[2].safeScan    = true;

    s.symbols[3].kind         = SymKind::DerefChain; // *(*typeDefSlot + 0x40) + 0x78 (vtable slot)
    s.symbols[3].baseSym      = 1;
    s.symbols[3].derefCount   = 2;
    s.symbols[3].derefOffs[0] = 0x00;
    s.symbols[3].derefOffs[1] = 0x40;
    s.symbols[3].offset       = 0x78;

    s.assertCount = 1;
    s.asserts[0]  = { AssertKind::DerefEqual, 3, 2 }; // *vtableSlot == origGetValue

    s.hookCount = 1;
    s.hooks[0].kind        = HookKind::PointerSlotPost;
    s.hooks[0].targetSym   = 3;
    s.hooks[0].expectedSym = 2;
    s.hooks[0].scale       = { true, Loc::Arg2, 0x18 }; // *(float*)(self + 0x18)
    s.hooks[0].writeCount  = 2;
    s.hooks[0].writes[0]   = { WriteOp::Kind::StoreF32, Loc::RetVal, 0x0, ValSrc::StickX, 0 };
    s.hooks[0].writes[1]   = { WriteOp::Kind::StoreF32, Loc::RetVal, 0x4, ValSrc::StickY, 0 };
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
