#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mod::spec {

constexpr uint32_t kMaxSymbols  = 8;
constexpr uint32_t kMaxAsserts  = 4;
constexpr uint32_t kMaxWrites   = 4;
constexpr uint32_t kMaxHooks    = 4;
constexpr uint32_t kMaxDerefOps = 4;

/// Uniform Win64 register/argument snapshot passed to ABI-agnostic pre/post hooks.
/// Field offsets are referenced directly by the shared x64 assembly stubs in `spec.cpp`.
struct alignas(16) HookFrame {
    uint64_t  rcx;        // +0x00 (arg 0)
    uint64_t  rdx;        // +0x08 (arg 1)
    uint64_t  r8;         // +0x10 (arg 2)
    uint64_t  r9;         // +0x18 (arg 3)
    uint64_t  rax;        // +0x20 (integer/pointer return value on post-hook)
    uint64_t  retAddr;    // +0x28 (caller return address)
    uint64_t* stackArgs;  // +0x30 (caller arg 4 at [entry_rsp + 0x28]; stackArgs[i] = arg(4+i))
    uint64_t  preFlags;   // +0x38 (bit 0 = pre-gate passed)
    uint8_t   xmm0[16];   // +0x40 (float/double arg 0 & return value)
    uint8_t   xmm1[16];   // +0x50
    uint8_t   xmm2[16];   // +0x60
    uint8_t   xmm3[16];   // +0x70

    uint64_t Arg(uint32_t index) const {
        switch (index) {
            case 0: return rcx;
            case 1: return rdx;
            case 2: return r8;
            case 3: return r9;
            default: return stackArgs ? stackArgs[index - 4] : 0;
        }
    }

    void SetArg(uint32_t index, uint64_t value) {
        switch (index) {
            case 0: rcx = value; break;
            case 1: rdx = value; break;
            case 2: r8  = value; break;
            case 3: r9  = value; break;
            default:
                if (stackArgs) stackArgs[index - 4] = value;
                break;
        }
    }

    float Xmm0F32() const {
        float v = 0.0f;
        std::memcpy(&v, xmm0, sizeof(v));
        return v;
    }

    void SetXmm0F32(float v) {
        std::memcpy(xmm0, &v, sizeof(v));
    }
};

static_assert(sizeof(HookFrame) == 0x80, "HookFrame size must match x64 asm stubs");
static_assert(offsetof(HookFrame, rcx) == 0x00);
static_assert(offsetof(HookFrame, rax) == 0x20);
static_assert(offsetof(HookFrame, retAddr) == 0x28);
static_assert(offsetof(HookFrame, stackArgs) == 0x30);
static_assert(offsetof(HookFrame, preFlags) == 0x38);
static_assert(offsetof(HookFrame, xmm0) == 0x40);

/// General-purpose register indices for `MidBranchGuard` frames.
enum class Gpr : uint8_t {
    Rax = 0, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi,
    R8, R9, R10, R11, R12, R13, R14, R15
};

/// Full GPR snapshot passed to `MidBranchGuard` evaluation.
struct MidFrame {
    uint64_t gpr[16];
};

/// Resolved symbol addresses for a `GameSpec`.
struct ResolvedSyms {
    uint8_t* addr[kMaxSymbols] = {};
};

using CustomHookFn    = void (*)(HookFrame& frame, const ResolvedSyms& syms);
using ActionAllowedFn = bool (*)(const HookFrame& frame, const ResolvedSyms& syms, uint32_t actionId);

enum class SymKind : uint8_t {
    None = 0,
    Pattern,        // Exact byte pattern in (moduleName, sectionName)
    PatternMasked,  // Masked int16_t pattern (hook::kAny wildcards)
    Rel32From,      // hook::ResolveRel32(syms[baseSym] + offset)
    OffsetFrom,     // syms[baseSym] + offset
    DerefChain,     // Follow derefOffs[0..derefCount-1] then add offset
};

struct SymbolSpec {
    SymKind        kind         = SymKind::None;
    const wchar_t* moduleName   = nullptr;   // nullptr = host executable
    const char*    sectionName  = ".text";   // ".xcode" on host falls back to ".text"
    const uint8_t* pat          = nullptr;   // for Pattern
    const int16_t* maskedPat    = nullptr;   // for PatternMasked
    size_t         patLen       = 0;
    bool           safeScan     = false;     // VirtualQuery-guarded scan
    bool           optional     = false;     // do not fail Install if unresolved
    size_t         backOffset   = 0;         // subtract from pattern match (mid-fn -> prologue)
    uint8_t        checkByte0   = 0;
    uint8_t        checkByte1   = 0;
    uint8_t        checkCount   = 0;         // sanity-check first 0..2 bytes at target
    size_t         minTailBytes = 0;         // required bytes remaining after match+patLen
    uint32_t       baseSym      = 0;         // base symbol for Rel32From/OffsetFrom/DerefChain
    intptr_t       offset       = 0;         // displacement offset or final offset
    size_t         derefOffs[kMaxDerefOps] = {};
    uint32_t       derefCount   = 0;
};

enum class AssertKind : uint8_t {
    None = 0,
    Equal,       // syms[symA] == syms[symB]
    DerefEqual,  // IsReadableRegion(syms[symA], 8) && *(void**)syms[symA] == syms[symB]
};

struct AssertSpec {
    AssertKind kind = AssertKind::None;
    uint32_t   symA = 0;
    uint32_t   symB = 0;
};

enum class HookKind : uint8_t {
    None = 0,
    InlinePre,        // Inline hook running before original (tail-jumps to trampoline)
    InlinePost,       // Inline hook running after original (shadow return-address stack)
    PointerSlotPost,  // Atomic pointer-slot/vtable swap to post-hook stub
    StubReturnZero,   // Patch target with jump to `return 0` (no trampoline)
    MidBranchGuard,   // Mid-function non-clobbering WASD/KBM branch guard
};

enum class Loc : uint8_t {
    None = 0,
    Arg0, Arg1, Arg2, Arg3,
    Arg4, Arg5, Arg6, Arg7,
    RetVal,    // frame.rax
    RetAddr,   // frame.retAddr
    SymAddr,   // resolved.addr[symIdx]
};

enum class ValSrc : uint8_t {
    None = 0,
    StickX,
    StickY,
    StickVec2A,  // pointer to per-thread float[2] { stickX, stickY }
    StickVec2B,  // second per-thread float[2] { stickX, stickY }
    Const,
};

struct FilterSpec {
    Loc      lhs         = Loc::None;
    bool     useSym      = false;
    uint32_t rhsSym      = 0;
    uint64_t rhsConst    = 0;
    bool     mask32      = false; // compare low 32 bits (int32_t/uint32_t args)
    bool     deref       = false; // read scalar at *(lhs + derefOffset) before comparing
    size_t   derefOffset = 0;
    uint8_t  derefSize   = 4;     // 1, 4, or 8 bytes when deref is true
};

enum class ActionAxisMode : uint8_t {
    None = 0,
    SignedXY,  // 2 signed axes: id[0] -> stickX, id[1] -> stickY
    HalfAxes4, // 4 positive half-axes: id[0] -> +Y, id[1] -> -Y, id[2] -> +X, id[3] -> -X
};

enum class ReturnMerge : uint8_t {
    Replace = 0, // overwrite xmm0 with stickVal
    Max,         // overwrite xmm0 only if stickVal > xmm0
};

/// Declarative per-action scalar getter (`float GetAction(mgr, actionId)` -> `xmm0`).
struct ActionAxisSpec {
    ActionAxisMode  mode          = ActionAxisMode::None;
    Loc             actionLoc     = Loc::Arg1;
    bool            derefAction   = false; // true: actionId = *(uint32_t*)(actionLoc + derefOffset)
    size_t          derefOffset   = 0;
    bool            idsFromSyms   = false; // true: ids[i] is symIdx pointing to uint32_t global
    uint32_t        ids[4]        = {};    // SignedXY: {X, Y}; HalfAxes4: {+Y, -Y, +X, -X}
    ReturnMerge     merge         = ReturnMerge::Replace;
    bool            zeroIfBlocked = false; // true: write 0.0f when isAllowed returns false
    ActionAllowedFn isAllowed     = nullptr;
};

struct PreGateSpec {
    bool     enabled    = false;
    uint32_t fnSym      = 0;     // uint8_t(__fastcall*)(void* arg)
    Loc      argLoc     = Loc::None;
    bool     expectZero = true;
};

struct ScaleSpec {
    bool   enabled = false;
    Loc    base    = Loc::None;
    size_t offset  = 0;
};

struct WriteOp {
    enum class Kind : uint8_t {
        None = 0,
        StoreF32,      // *(float*)(base + offset) = stickX/Y
        StoreU8,       // *(uint8_t*)(base + offset) = constVal
        SetArgPtr,     // replace arg register with scratch Vec2 pointer (requires original arg != 0)
        SetRetF32,     // frame.SetXmm0F32(stickX/Y)
    };
    Kind     kind     = Kind::None;
    Loc      base     = Loc::None;
    size_t   offset   = 0;
    ValSrc   src      = ValSrc::None;
    uint32_t constVal = 0;
};

struct MidGuardSpec {
    size_t   copyOffset = 0;
    size_t   copyLen    = 0;
    uint32_t skipSym    = 0;
    uint32_t flagSym    = 0;
    Gpr      vecPtrReg  = Gpr::Rax;
    bool     cmpWithReg = false; // false: skip if *flagSym == 0; true: skip if *flagSym == (uint8_t)cmpReg
    Gpr      cmpReg     = Gpr::R13;
};

struct HookSpec {
    HookKind     kind          = HookKind::None;
    uint32_t     targetSym     = 0;
    uint32_t     expectedSym   = 0;     // PointerSlotPost: expected slot value
    size_t       patchLen      = 0;     // Inline* / StubReturnZero / MidBranchGuard
    bool         optional      = false; // skip silently if targetSym unresolved
    PreGateSpec  preGate       = {};
    FilterSpec   filter        = {};
    uint8_t        nonNullArgs   = 0;     // bitmask of Arg0..Arg7 that must be non-zero
    bool           clampCircle   = false; // clamp stick vector magnitude to unit circle
    ScaleSpec      scale         = {};
    ActionAxisSpec actionAxis    = {};    // per-action scalar return dispatcher (`xmm0`)
    WriteOp        writes[kMaxWrites] = {};
    uint32_t       writeCount    = 0;
    MidGuardSpec   midGuard      = {};
    CustomHookFn   custom        = nullptr; // optional escape hatch replacing declarative writes
};

struct GameSpec {
    const wchar_t* exeName       = nullptr;
    bool           deferred      = false; // run resolution/install in a background CreateThread loop
    uint32_t       retryDelayMs  = 50;
    uint32_t       maxRetries    = 1200;
    SymbolSpec     symbols[kMaxSymbols] = {};
    uint32_t       symbolCount   = 0;
    AssertSpec     asserts[kMaxAsserts] = {};
    uint32_t       assertCount   = 0;
    HookSpec       hooks[kMaxHooks]     = {};
    uint32_t       hookCount     = 0;
};

/// Install all hooks described by `spec` (verifying `exeName` first).
bool Install(const GameSpec& spec);

/// Low-level test/custom entrypoint: install a single `HookSpec` directly on pre-resolved `syms`.
bool InstallHook(const HookSpec& spec, const ResolvedSyms& syms);

} // namespace mod::spec
