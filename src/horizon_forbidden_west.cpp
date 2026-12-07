// Horizon Forbidden West (v1.5.80.0) MKB input hook.
// Hooks FUN_1401c7460 and injects DirectInput left-stick X/Y floats into `outState`.

#include "headers/game.h"
#include "headers/spec.h"

#include <cstdint>

namespace mod::game {
namespace {

// Unique 25-byte prologue of FUN_1401c7460 in HorizonForbiddenWest.exe (.text RVA 0x1C7460).
// First 3 instructions (15 bytes) contain no RIP-relative operands.
constexpr uint8_t kMkbPollSig[] = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48,
    0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57,
    0x48, 0x83, 0xEC, 0x60, 0xC5, 0xF8, 0x29, 0x70, 0xE8
};

// uint8_t __fastcall MkbPoll(void* nxInputImpl, int deviceIndex, uint8_t* outState)
constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"HorizonForbiddenWest.exe";

    s.symbolCount = 1;
    s.symbols[0].kind   = SymKind::Pattern;
    s.symbols[0].pat    = kMkbPollSig;
    s.symbols[0].patLen = sizeof(kMkbPollSig);

    s.hookCount = 1;
    s.hooks[0].kind       = HookKind::InlinePost;
    s.hooks[0].targetSym  = 0;
    s.hooks[0].patchLen   = 15;
    s.hooks[0].writeCount = 2;
    s.hooks[0].writes[0]  = { WriteOp::Kind::StoreF32, Loc::Arg2, 0x0, ValSrc::StickX, 0 };
    s.hooks[0].writes[1]  = { WriteOp::Kind::StoreF32, Loc::Arg2, 0x4, ValSrc::StickY, 0 };
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
