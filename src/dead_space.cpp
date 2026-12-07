// Dead Space (2023) (`Dead Space.exe`, Frostbite) MKB movement-axis input hook.
// Hooks FUN_141cdd2a0 (EntryInputTranslator::update) to inject DirectInput left-stick
// X/Y floats into EntryInputState for EIAStrafe / EIAThrottle in Keyboard/Mouse mode,
// and blocks FUN_141ce5bf0 so InputMan does not natively poll the same DirectInput8 stick.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/spec.h"

#include <cstdint>

namespace mod::game {
namespace {

// uint32_t __fastcall ResolveEntryInputActionIndex(uint32_t actionHash)
// Returns the action slot index (< 0xA0) in EntryInputState, or 0xFF if unmapped.
using ResolveActionIdxFn = uint32_t(__fastcall*)(uint32_t actionHash);

constexpr uint32_t kEiaThrottle = 0xE5A74AE0u; // +Forward / -Backward
constexpr uint32_t kEiaStrafe   = 0x403A2BDFu; // +Right   / -Left

uint32_t g_throttleIdx = 0xFFu;
uint32_t g_strafeIdx   = 0xFFu;

// Unique 21-byte body sequence at FUN_141cdd2a0 + 0x6A in Dead Space.exe (.xcode RVA 0x1CDD30A).
// First 6 prologue instructions at FUN_141cdd2a0 (17 bytes) contain no RIP-relative operands:
//   40 55                   push rbp
//   41 54 / 41 55 / 41 56   push r12 / r13 / r14
//   41 57                   push r15
//   48 81 EC D0 01 00 00    sub rsp, 0x1d0
constexpr uint8_t kEntryInputUpdateSig[] = {
    0x48, 0x8D, 0x99, 0x20, 0x01, 0x00, 0x00,
    0x48, 0x89, 0x4D, 0x10,
    0x4C, 0x8B, 0xF9,
    0x4C, 0x89, 0x4D, 0x18,
    0x48, 0x8B, 0xCB
};

// Unique 51-byte hash-table lookup loop at FUN_141cd5430 + 0x30 in Dead Space.exe
// (.xcode RVA 0x1CD5460), used to resolve EntryInputAction hashes to slot indices at runtime.
constexpr uint8_t kResolveActionIdxSig[] = {
    0x3B, 0x08, 0x74, 0x2F, 0x48, 0x8B, 0x40, 0x08,
    0x48, 0x85, 0xC0, 0x75, 0xF3, 0x4A, 0x8B, 0x04,
    0xC2, 0x4A, 0x8D, 0x0C, 0xC2, 0x48, 0x89, 0x4C,
    0x24, 0x08, 0x48, 0x89, 0x04, 0x24, 0x48, 0x8D,
    0x04, 0x24, 0x48, 0x8B, 0x00, 0x4A, 0x3B, 0x04,
    0xC2, 0x74, 0x0F, 0x8B, 0x40, 0x04, 0x48, 0x83,
    0xC4, 0x18, 0xC3
};

// Unique 17-byte prologue of FUN_141ce5bf0 in Dead Space.exe (.xcode RVA 0x1CE5BF0).
// All 6 instructions contain no RIP-relative operands.
constexpr uint8_t kEnumDiGamepadsSig[] = {
    0x40, 0x53, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x48,
    0x8B, 0xD9, 0x48, 0x8B, 0xFA, 0x48, 0x83, 0xC1,
    0x14
};

/// Writes an analog float into EntryInputState slot `idx` and tags its origin as Keyboard (2).
/// Respects the action-enabled bitmask at `+0xA00` (menus, cutscenes, locked input), writes the
/// float at `+0x500 + idx*4`, and updates the per-device origin bitmasks (`+0xA18` Keyboard,
/// `+0xA2C` Mouse, `+0xA40` Pad) matching FUN_141cdc9d0.
///
/// Why this cannot be pure `GameSpec`: `GameSpec` only supports fixed-offset scalar writes,
/// whereas Frostbite requires runtime-indexed addressing (`+0x500 + idx*4`), 64-bit bitmask
/// gating (`+0xA00`), and conditional bit-set/clear mutations across three origin bitfields.
void InjectAxisAsKeyboard(uint8_t* state, uint32_t idx, float value) {
    if (idx >= 0xA0u) return;

    const auto* enabled = reinterpret_cast<const uint64_t*>(state + 0xA00);
    if (((enabled[idx >> 6u] >> (idx & 63u)) & 1ull) == 0ull) return;

    *reinterpret_cast<float*>(state + 0x500 + static_cast<size_t>(idx) * 4u) = value;

    const uint8_t mask = static_cast<uint8_t>(1u << (idx & 7u));
    const size_t  off  = idx >> 3u;
    if (value != 0.0f) {
        state[0xA18 + off] |= mask;
    } else {
        state[0xA18 + off] &= static_cast<uint8_t>(~mask);
    }
    state[0xA2C + off] &= static_cast<uint8_t>(~mask);
    state[0xA40 + off] &= static_cast<uint8_t>(~mask);
}

/// Post-hook callback for EntryInputTranslator::update (FUN_141cdd2a0):
///   Arg0 = translator, Arg2 = outEntryInputState, syms.addr[1] = ResolveEntryInputActionIndex.
///
/// Why this cannot be pure `GameSpec`: lazily invokes and caches results from the game's
/// `ResolveEntryInputActionIndex(hash)` helper at runtime, delegates bitmask-guarded writes to
/// `InjectAxisAsKeyboard`, and conditionally overwrites `*(*(translator + 0x08) + 0xAC) = 2`
/// only when `*activeDev != 0` — combining dynamic helper calls, state caching, and conditional
/// pointer-chased writes beyond `GameSpec`'s static write list.
void OnEntryInputUpdate(spec::HookFrame& frame, const spec::ResolvedSyms& syms) {
    auto* outEntryInputState = reinterpret_cast<uint8_t*>(frame.Arg(2));
    auto  resolveActionIdx   = reinterpret_cast<ResolveActionIdxFn>(syms.addr[1]);
    if (!outEntryInputState || !resolveActionIdx) return;

    float stickX = 0.0f, stickY = 0.0f;
    if (!directinput::PollLeftStick(stickX, stickY)) return;

    if (g_throttleIdx == 0xFFu) g_throttleIdx = resolveActionIdx(kEiaThrottle);
    if (g_strafeIdx == 0xFFu)   g_strafeIdx   = resolveActionIdx(kEiaStrafe);

    InjectAxisAsKeyboard(outEntryInputState, g_throttleIdx, stickY);
    InjectAxisAsKeyboard(outEntryInputState, g_strafeIdx, stickX);

    if (auto* translator = reinterpret_cast<const uint8_t*>(frame.Arg(0))) {
        auto* inputMgr = *reinterpret_cast<uint8_t* const*>(translator + 0x08);
        if (inputMgr) {
            auto* activeDev = reinterpret_cast<int32_t*>(inputMgr + 0xAC);
            if (*activeDev != 0) {
                *activeDev = 2;
            }
        }
    }
}

constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"Dead Space.exe";

    s.symbolCount = 3;
    s.symbols[0].kind        = SymKind::Pattern; // EntryInputTranslator::update
    s.symbols[0].sectionName = ".xcode";
    s.symbols[0].pat         = kEntryInputUpdateSig;
    s.symbols[0].patLen      = sizeof(kEntryInputUpdateSig);
    s.symbols[0].backOffset  = 0x6Au;
    s.symbols[0].checkCount  = 2;
    s.symbols[0].checkByte0  = 0x40;
    s.symbols[0].checkByte1  = 0x55;

    s.symbols[1].kind        = SymKind::Pattern; // ResolveEntryInputActionIndex
    s.symbols[1].sectionName = ".xcode";
    s.symbols[1].pat         = kResolveActionIdxSig;
    s.symbols[1].patLen      = sizeof(kResolveActionIdxSig);
    s.symbols[1].backOffset  = 0x30u;
    s.symbols[1].checkCount  = 2;
    s.symbols[1].checkByte0  = 0x48;
    s.symbols[1].checkByte1  = 0x83;

    s.symbols[2].kind        = SymKind::Pattern; // InputMan DI8 EnumDevices callback (optional)
    s.symbols[2].sectionName = ".xcode";
    s.symbols[2].pat         = kEnumDiGamepadsSig;
    s.symbols[2].patLen      = sizeof(kEnumDiGamepadsSig);
    s.symbols[2].optional    = true;

    s.hookCount = 2;
    s.hooks[0].kind        = HookKind::InlinePost;
    s.hooks[0].targetSym   = 0;
    s.hooks[0].patchLen    = 17;
    s.hooks[0].nonNullArgs = (1u << 2);
    s.hooks[0].custom      = &OnEntryInputUpdate;

    s.hooks[1].kind      = HookKind::StubReturnZero;
    s.hooks[1].targetSym = 2;
    s.hooks[1].patchLen  = 17;
    s.hooks[1].optional  = true;
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
