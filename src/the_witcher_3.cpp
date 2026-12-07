// The Witcher 3: Wild Hunt (witcher3.exe, Next-Gen DX12) MKB movement-axis input hook.
// Hooks FUN_142418b00 (CInputManager::GetFakeAxisValue) and injects DirectInput
// left-stick X/Y floats for GI_AxisLeftX / GI_AxisLeftY while the game remains in
// PC (Keyboard/Mouse) input mode (`m_lastUsedDevice == 1 || 2`).

#include "headers/game.h"
#include "headers/hook.h"
#include "headers/spec.h"

#include <cstdint>
#include <cstring>
#include <iterator>

namespace mod::game {
namespace {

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

// Unique 32-byte prefix of FUN_14241e6e0 (CInputManager::GetActionValue) in witcher3.exe
// (.text RVA 0x241E6E0), used to resolve the runtime CName globals for GI_AxisLeftX (+0x18)
// and GI_AxisLeftY (+0x20) from its RIP-relative `cmp eax, [rip+disp32]` (3B 05) operands.
constexpr int16_t kGetActionValueSig[] = {
    0x48, 0x83, 0xEC, 0x28, 0x8B, 0x81, 0x5C, 0x01,
    0x00, 0x00, 0x83, 0xF8, 0x01, 0x74, 0x05, 0x83,
    0xF8, 0x02, 0x75, 0x12, 0x8B, 0x02, 0x3B, 0x05,
    hook::kAny, hook::kAny, hook::kAny, hook::kAny,
    hook::kAny, hook::kAny, 0x3B, 0x05
};

/// Replicates FUN_142418b00's active-context (+0x60) and ignored-action (+0xa4) guards
/// directly so analog movement works even before the first digital WASD keypress (when
/// CInputManager's lazy `m_fakeAxisEntries` array at +0xc8 has not been populated yet).
///
/// Why this cannot be pure `GameSpec`: performs pointer-range bounds checking (`curCtx == ctxEnd`)
/// and linear search loops over two runtime-sized engine arrays — the active context's strided
/// `SInputAction` table (`curCtx + 0x04`, stride `0x20`) and the `IgnoreGameInput` array
/// (`inputMgr + 0xa4`). `GameSpec` intentionally omits loops and dynamic array traversal.
bool IsAxisActionAllowed(
    const spec::HookFrame& frame, const spec::ResolvedSyms&, uint32_t actionName) {
    const auto* inputMgr = reinterpret_cast<const uint8_t*>(frame.Arg(0));
    if (!inputMgr) return false;
    const auto* curCtx   = *reinterpret_cast<const uint8_t* const*>(inputMgr + 0x60);
    const auto* ctxBegin = *reinterpret_cast<const uint8_t* const*>(inputMgr + 0x68);
    const uint32_t ctxCount = *reinterpret_cast<const uint32_t*>(inputMgr + 0x70);
    const uint8_t* ctxEnd   = ctxBegin + static_cast<size_t>(ctxCount) * 0x28;
    if (!curCtx || curCtx == ctxEnd) return false;

    // Active context SInputAction table: unaligned ptr at +0x04, count at +0x0c, stride 0x20.
    uint64_t actionsAddr = 0;
    std::memcpy(&actionsAddr, curCtx + 0x04, sizeof(actionsAddr));
    const uint32_t actionsCount = *reinterpret_cast<const uint32_t*>(curCtx + 0x0c);
    const auto* actions = reinterpret_cast<const uint8_t*>(actionsAddr);
    if (!actions || actionsCount == 0) return false;

    bool found = false;
    for (uint32_t i = 0; i < actionsCount; ++i) {
        if (*reinterpret_cast<const uint32_t*>(actions + static_cast<size_t>(i) * 0x20) == actionName) {
            found = true;
            break;
        }
    }
    if (!found) return false;

    // Ignored action list (`IgnoreGameInput`): unaligned ptr at +0xa4, count at +0xac.
    uint64_t ignoredAddr = 0;
    std::memcpy(&ignoredAddr, inputMgr + 0xa4, sizeof(ignoredAddr));
    const uint32_t ignoredCount = *reinterpret_cast<const uint32_t*>(inputMgr + 0xac);
    const auto* ignored = reinterpret_cast<const uint32_t*>(ignoredAddr);
    for (uint32_t i = 0; ignored && i < ignoredCount; ++i) {
        if (ignored[i] == actionName) return false;
    }

    return true;
}

constexpr spec::GameSpec MakeSpec() {
    using namespace spec;
    GameSpec s{};
    s.exeName = L"witcher3.exe";

    s.symbolCount = 4;
    s.symbols[0].kind   = SymKind::Pattern; // CInputManager::GetFakeAxisValue
    s.symbols[0].pat    = kGetFakeAxisSig;
    s.symbols[0].patLen = sizeof(kGetFakeAxisSig);

    s.symbols[1].kind         = SymKind::PatternMasked; // CInputManager::GetActionValue
    s.symbols[1].maskedPat    = kGetActionValueSig;
    s.symbols[1].patLen       = std::size(kGetActionValueSig);
    s.symbols[1].minTailBytes = 4;

    s.symbols[2].kind    = SymKind::Rel32From; // GI_AxisLeftX CName global
    s.symbols[2].baseSym = 1;
    s.symbols[2].offset  = 0x18;

    s.symbols[3].kind    = SymKind::Rel32From; // GI_AxisLeftY CName global
    s.symbols[3].baseSym = 1;
    s.symbols[3].offset  = 0x20;

    s.hookCount = 1;
    s.hooks[0].kind                     = HookKind::InlinePost;
    s.hooks[0].targetSym                = 0;
    s.hooks[0].patchLen                 = 16;
    s.hooks[0].nonNullArgs              = (1u << 0) | (1u << 1);
    s.hooks[0].actionAxis.mode          = ActionAxisMode::SignedXY;
    s.hooks[0].actionAxis.actionLoc     = Loc::Arg1;
    s.hooks[0].actionAxis.derefAction   = true;
    s.hooks[0].actionAxis.idsFromSyms   = true;
    s.hooks[0].actionAxis.ids[0]        = 2; // GI_AxisLeftX
    s.hooks[0].actionAxis.ids[1]        = 3; // GI_AxisLeftY
    s.hooks[0].actionAxis.merge         = ReturnMerge::Replace;
    s.hooks[0].actionAxis.zeroIfBlocked = true;
    s.hooks[0].actionAxis.isAllowed     = &IsAxisActionAllowed;
    return s;
}

constexpr spec::GameSpec kSpec = MakeSpec();

} // namespace

bool Install() {
    return spec::Install(kSpec);
}

} // namespace mod::game
