// Declarative GameSpec resolver and ABI-agnostic Win64 HookFrame trampoline runner.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "../headers/spec.h"
#include "../headers/gamepad.h"
#include "../headers/hook.h"

#include <windows.h>
#include <cstdint>
#include <cstring>

namespace mod::spec {
namespace {

constexpr uint32_t kMaxInstances   = 16;
constexpr uint32_t kMaxMidGuards   = 8;
constexpr uint32_t kMaxShadowDepth = 32;

struct HookInstance {
    HookSpec     spec;
    ResolvedSyms syms;
    void*        origFn = nullptr;
};

struct MidGuardInstance {
    MidGuardSpec spec;
    const uint8_t* skipAddr        = nullptr;
    const uint8_t* fallthroughAddr = nullptr;
    const uint8_t* flagAddr        = nullptr;
};

struct ShadowEntry {
    HookInstance* inst;
    HookFrame     frame;
    uint64_t      entryRsp;
};

struct ThreadState {
    ShadowEntry shadow[kMaxShadowDepth];
    uint32_t    depth;
    float       scratchVecA[2];
    float       scratchVecB[2];
};

HookInstance     g_instances[kMaxInstances]  = {};
LONG             g_instanceCount             = 0;
MidGuardInstance g_midGuards[kMaxMidGuards]  = {};
LONG             g_midGuardCount             = 0;
DWORD            g_tlsIndex                  = TLS_OUT_OF_INDEXES;

bool EnsureTls() {
    if (g_tlsIndex != TLS_OUT_OF_INDEXES) return true;
    DWORD idx = TlsAlloc();
    if (idx == TLS_OUT_OF_INDEXES) return false;
    DWORD prev = static_cast<DWORD>(InterlockedCompareExchange(
        reinterpret_cast<volatile LONG*>(&g_tlsIndex),
        static_cast<LONG>(idx),
        static_cast<LONG>(TLS_OUT_OF_INDEXES)));
    if (prev != TLS_OUT_OF_INDEXES) {
        TlsFree(idx);
    }
    return true;
}

ThreadState* GetThreadState() {
    if (g_tlsIndex == TLS_OUT_OF_INDEXES) return nullptr;
    auto* ts = static_cast<ThreadState*>(TlsGetValue(g_tlsIndex));
    if (!ts) {
        ts = static_cast<ThreadState*>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ThreadState)));
        if (ts) {
            TlsSetValue(g_tlsIndex, ts);
        }
    }
    return ts;
}

uint64_t ReadLoc(const HookFrame& frame, const ResolvedSyms& syms, Loc loc, uint32_t symIdx = 0) {
    switch (loc) {
        case Loc::Arg0:    return frame.Arg(0);
        case Loc::Arg1:    return frame.Arg(1);
        case Loc::Arg2:    return frame.Arg(2);
        case Loc::Arg3:    return frame.Arg(3);
        case Loc::Arg4:    return frame.Arg(4);
        case Loc::Arg5:    return frame.Arg(5);
        case Loc::Arg6:    return frame.Arg(6);
        case Loc::Arg7:    return frame.Arg(7);
        case Loc::RetVal:  return frame.rax;
        case Loc::RetAddr: return frame.retAddr;
        case Loc::SymAddr:
            return (symIdx < kMaxSymbols) ? reinterpret_cast<uint64_t>(syms.addr[symIdx]) : 0;
        case Loc::None:
        default:
            return 0;
    }
}

bool CheckFilter(const HookSpec& spec, const HookFrame& frame, const ResolvedSyms& syms) {
    if (spec.filter.lhs == Loc::None) return true;
    uint64_t lhs = ReadLoc(frame, syms, spec.filter.lhs);
    if (spec.filter.deref) {
        auto* base = reinterpret_cast<const uint8_t*>(lhs);
        if (!base) return false;
        const uint8_t* ptr = base + spec.filter.derefOffset;
        if (spec.filter.derefSize == 1) {
            lhs = *ptr;
        } else if (spec.filter.derefSize == 8) {
            uint64_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            lhs = v;
        } else {
            uint32_t v = 0;
            std::memcpy(&v, ptr, sizeof(v));
            lhs = v;
        }
    }
    uint64_t rhs = spec.filter.useSym
        ? ReadLoc(frame, syms, Loc::SymAddr, spec.filter.rhsSym)
        : spec.filter.rhsConst;
    if (spec.filter.mask32) {
        lhs &= 0xFFFFFFFFull;
        rhs &= 0xFFFFFFFFull;
    }
    return lhs == rhs;
}

bool PollStick(bool clampCircle, float& x, float& y) {
    return clampCircle ? directinput::PollLeftStickClamped(x, y)
                       : directinput::PollLeftStick(x, y);
}

bool ReadActionIdTarget(const ActionAxisSpec& aa, const ResolvedSyms& syms, uint32_t slot, uint32_t& out) {
    if (!aa.idsFromSyms) {
        out = aa.ids[slot];
        return true;
    }
    const uint32_t symIdx = aa.ids[slot];
    if (symIdx >= kMaxSymbols || !syms.addr[symIdx]) return false;
    std::memcpy(&out, syms.addr[symIdx], sizeof(out));
    return true;
}

void ExecuteActionAxis(const HookSpec& spec, HookFrame& frame, const ResolvedSyms& syms) {
    const ActionAxisSpec& aa = spec.actionAxis;
    uint64_t rawAction = ReadLoc(frame, syms, aa.actionLoc);
    uint32_t actionId  = 0;
    if (aa.derefAction) {
        if (!rawAction) return;
        std::memcpy(&actionId,
                    reinterpret_cast<const uint8_t*>(rawAction) + aa.derefOffset,
                    sizeof(actionId));
    } else {
        actionId = static_cast<uint32_t>(rawAction);
    }

    int matchedSlot = -1;
    const uint32_t slotCount = (aa.mode == ActionAxisMode::SignedXY) ? 2u : 4u;
    for (uint32_t i = 0; i < slotCount; ++i) {
        uint32_t targetId = 0;
        if (!ReadActionIdTarget(aa, syms, i, targetId)) return;
        if (actionId == targetId) {
            matchedSlot = static_cast<int>(i);
            break;
        }
    }
    if (matchedSlot < 0) return;

    float sx = 0.0f, sy = 0.0f;
    if (!PollStick(spec.clampCircle, sx, sy)) return;

    if (spec.scale.enabled) {
        auto* base = reinterpret_cast<const uint8_t*>(ReadLoc(frame, syms, spec.scale.base));
        if (!base) return;
        float scale = 1.0f;
        std::memcpy(&scale, base + spec.scale.offset, sizeof(scale));
        sx *= scale;
        sy *= scale;
    }

    float stickVal = 0.0f;
    if (aa.mode == ActionAxisMode::SignedXY) {
        stickVal = (matchedSlot == 0) ? sx : sy;
    } else {
        switch (matchedSlot) {
            case 0: stickVal = (sy > 0.0f) ?  sy : 0.0f; break; // +Y (Forward)
            case 1: stickVal = (sy < 0.0f) ? -sy : 0.0f; break; // -Y (Backward)
            case 2: stickVal = (sx > 0.0f) ?  sx : 0.0f; break; // +X (Right)
            case 3: stickVal = (sx < 0.0f) ? -sx : 0.0f; break; // -X (Left)
            default: return;
        }
    }

    if (aa.merge == ReturnMerge::Max && stickVal <= frame.Xmm0F32()) return;

    if (aa.isAllowed && !aa.isAllowed(frame, syms, actionId)) {
        if (aa.zeroIfBlocked) {
            frame.SetXmm0F32(0.0f);
        }
        return;
    }

    frame.SetXmm0F32(stickVal);
}

bool CheckNonNullArgs(uint8_t mask, const HookFrame& frame) {
    for (uint32_t i = 0; i < 8; ++i) {
        if ((mask & (1u << i)) && frame.Arg(i) == 0) return false;
    }
    return true;
}

void ExecuteWrites(const HookSpec& spec, HookFrame& frame, const ResolvedSyms& syms, ThreadState* ts) {
    float scale = 1.0f;
    if (spec.scale.enabled) {
        auto* base = reinterpret_cast<const uint8_t*>(ReadLoc(frame, syms, spec.scale.base));
        if (!base) return;
        std::memcpy(&scale, base + spec.scale.offset, sizeof(scale));
    }

    float stickX = 0.0f, stickY = 0.0f;
    if (!PollStick(spec.clampCircle, stickX, stickY)) return;

    stickX *= scale;
    stickY *= scale;

    if (ts) {
        ts->scratchVecA[0] = stickX;
        ts->scratchVecA[1] = stickY;
        ts->scratchVecB[0] = stickX;
        ts->scratchVecB[1] = stickY;
    }

    for (uint32_t i = 0; i < spec.writeCount && i < kMaxWrites; ++i) {
        const WriteOp& op = spec.writes[i];
        switch (op.kind) {
            case WriteOp::Kind::StoreF32: {
                auto* base = reinterpret_cast<uint8_t*>(ReadLoc(frame, syms, op.base));
                if (!base) break;
                const float val = (op.src == ValSrc::StickX) ? stickX : stickY;
                std::memcpy(base + op.offset, &val, sizeof(val));
                break;
            }
            case WriteOp::Kind::StoreU8: {
                auto* base = reinterpret_cast<uint8_t*>(ReadLoc(frame, syms, op.base));
                if (!base) break;
                base[op.offset] = static_cast<uint8_t>(op.constVal);
                break;
            }
            case WriteOp::Kind::SetArgPtr: {
                if (!ts) break;
                const uint32_t argIdx = static_cast<uint32_t>(op.base) - static_cast<uint32_t>(Loc::Arg0);
                if (argIdx >= 8 || frame.Arg(argIdx) == 0) break;
                void* ptr = (op.src == ValSrc::StickVec2B)
                    ? static_cast<void*>(ts->scratchVecB)
                    : static_cast<void*>(ts->scratchVecA);
                frame.SetArg(argIdx, reinterpret_cast<uint64_t>(ptr));
                break;
            }
            case WriteOp::Kind::SetRetF32: {
                const float val = (op.src == ValSrc::StickX) ? stickX : stickY;
                frame.SetXmm0F32(val);
                break;
            }
            case WriteOp::Kind::None:
            default:
                break;
        }
    }
}

void RunHookLogic(HookInstance* inst, HookFrame& frame, ThreadState* ts) {
    if (inst->spec.preGate.enabled && (frame.preFlags & 1ull) == 0) return;
    if (!CheckFilter(inst->spec, frame, inst->syms)) return;
    if (!CheckNonNullArgs(inst->spec.nonNullArgs, frame)) return;

    if (inst->spec.custom) {
        inst->spec.custom(frame, inst->syms);
    } else if (inst->spec.actionAxis.mode != ActionAxisMode::None) {
        ExecuteActionAxis(inst->spec, frame, inst->syms);
    } else {
        ExecuteWrites(inst->spec, frame, inst->syms, ts);
    }
}

} // namespace
} // namespace mod::spec

extern "C" {

void SpecStubReturnZero();
void SpecSharedPreStub();
void SpecSharedPostEntryStub();
void SpecSharedPostReturnStub();
void SpecSharedMidGuardStub();

__attribute__((used))
void* __fastcall SpecDispatchPre(mod::spec::HookInstance* inst, mod::spec::HookFrame* frame) {
    if (inst && frame) {
        mod::spec::RunHookLogic(inst, *frame, mod::spec::GetThreadState());
    }
    return inst ? inst->origFn : nullptr;
}

__attribute__((used))
void* __fastcall SpecDispatchPostEnter(
    mod::spec::HookInstance* inst, mod::spec::HookFrame* frame, uint64_t entryRsp) {
    if (!inst || !frame) return nullptr;

    frame->preFlags = 1ull;
    if (inst->spec.preGate.enabled && inst->spec.preGate.fnSym < mod::spec::kMaxSymbols) {
        using GateFn = uint8_t(__fastcall*)(void*);
        auto fn = reinterpret_cast<GateFn>(inst->syms.addr[inst->spec.preGate.fnSym]);
        auto* arg = reinterpret_cast<void*>(
            mod::spec::ReadLoc(*frame, inst->syms, inst->spec.preGate.argLoc));
        if (fn && arg) {
            const uint8_t res = fn(arg);
            const bool pass = inst->spec.preGate.expectZero ? (res == 0) : (res != 0);
            frame->preFlags = pass ? 1ull : 0ull;
        }
    }

    if (auto* ts = mod::spec::GetThreadState()) {
        // Discard any stale shadow entries left behind by an earlier exception unwind.
        while (ts->depth > 0 && ts->shadow[ts->depth - 1].entryRsp <= entryRsp) {
            --ts->depth;
        }
        if (ts->depth < mod::spec::kMaxShadowDepth) {
            auto& slot    = ts->shadow[ts->depth++];
            slot.inst     = inst;
            slot.frame    = *frame;
            slot.entryRsp = entryRsp;
            *reinterpret_cast<void**>(entryRsp) = reinterpret_cast<void*>(&SpecSharedPostReturnStub);
        }
    }

    return inst->origFn;
}

__attribute__((used))
uint64_t __fastcall SpecDispatchPostLeave(uint64_t* pRax, uint8_t* pXmm0, uint64_t returnRsp) {
    auto* ts = mod::spec::GetThreadState();
    if (!ts || ts->depth == 0) return 0;

    const uint64_t expectedEntryRsp = returnRsp - 8ull;
    while (ts->depth > 0 && ts->shadow[ts->depth - 1].entryRsp < expectedEntryRsp) {
        --ts->depth;
    }
    if (ts->depth == 0) return 0;

    mod::spec::ShadowEntry entry = ts->shadow[--ts->depth];
    entry.frame.rax = *pRax;
    std::memcpy(entry.frame.xmm0, pXmm0, 16);

    mod::spec::RunHookLogic(entry.inst, entry.frame, ts);

    *pRax = entry.frame.rax;
    std::memcpy(pXmm0, entry.frame.xmm0, 16);
    return entry.frame.retAddr;
}

__attribute__((used))
const void* __fastcall SpecDispatchMidGuard(
    const mod::spec::MidGuardInstance* inst, const mod::spec::MidFrame* frame) {
    if (!inst || !frame) return nullptr;

    const auto* vecPtr = reinterpret_cast<const uint32_t*>(
        frame->gpr[static_cast<size_t>(inst->spec.vecPtrReg)]);
    if (vecPtr && (((vecPtr[0] | vecPtr[1]) & 0x7FFFFFFFu) != 0u)) {
        return inst->skipAddr;
    }

    if (inst->flagAddr) {
        const uint8_t flagVal = *inst->flagAddr;
        const uint8_t cmpVal  = inst->spec.cmpWithReg
            ? static_cast<uint8_t>(frame->gpr[static_cast<size_t>(inst->spec.cmpReg)])
            : 0u;
        if (flagVal == cmpVal) {
            return inst->skipAddr;
        }
    }

    return inst->fallthroughAddr;
}

} // extern "C"

/// Shared Win64 x64 assembly stubs for ABI-agnostic hooking.
///
/// C++ detour functions must match each target's exact signature and calling
/// convention; otherwise the compiler may clobber live registers or fail to
/// forward arguments/return values. Keeping these five stubs once here (paired
/// with tiny runtime thunks from `AllocDispatchStub` / `InstallHook`) lets all
/// per-game mods stay purely declarative `GameSpec` tables:
///   - `SpecStubReturnZero`       : Minimal `return 0` target (`StubReturnZero`).
///   - `SpecSharedPreStub`        : Saves Win64 arg regs into `HookFrame`, runs
///                                  `SpecDispatchPre`, restores regs, tail-jumps
///                                  to the original function (`InlinePre`).
///   - `SpecSharedPostEntryStub`  : Saves Win64 arg regs into `HookFrame`, calls
///                                  `SpecDispatchPostEnter` (which saves the real
///                                  return address on a TLS shadow stack and
///                                  redirects `[entry_rsp]` to `SpecSharedPostReturnStub`),
///                                  restores regs, and tail-jumps to the original.
///   - `SpecSharedPostReturnStub` : Catch-all return landing pad for post-hooks;
///                                  saves `rax`/`xmm0`, calls `SpecDispatchPostLeave`,
///                                  restores return regs, and jumps to the real caller.
///   - `SpecSharedMidGuardStub`   : Mid-function hook stub where any GPR, `xmm0`-`xmm5`,
///                                  or `RFLAGS` may be live and `rsp` may be unaligned;
///                                  preserves all volatile state around
///                                  `SpecDispatchMidGuard` and branches via `ret`.
__asm__(
    ".intel_syntax noprefix\n"
    ".text\n"

    // StubReturnZero: immediately returns 0 to the caller (no trampoline).
    ".globl SpecStubReturnZero\n"
    "SpecStubReturnZero:\n"
    "  xor eax, eax\n"
    "  ret\n"

    // InlinePre: entry r10 = HookInstance* (set by AllocDispatchStub).
    // Captures Win64 args into HookFrame at [rsp + 0x20], calls SpecDispatchPre,
    // restores all arg registers, and tail-jumps to origFn (returned in rax).
    ".globl SpecSharedPreStub\n"
    "SpecSharedPreStub:\n"
    "  sub rsp, 0xA8\n"
    "  mov [rsp + 0x20 + 0x00], rcx\n"
    "  mov [rsp + 0x20 + 0x08], rdx\n"
    "  mov [rsp + 0x20 + 0x10], r8\n"
    "  mov [rsp + 0x20 + 0x18], r9\n"
    "  mov qword ptr [rsp + 0x20 + 0x20], 0\n"
    "  mov rax, [rsp + 0xA8]\n"
    "  mov [rsp + 0x20 + 0x28], rax\n"
    "  lea rax, [rsp + 0xD0]\n"
    "  mov [rsp + 0x20 + 0x30], rax\n"
    "  mov qword ptr [rsp + 0x20 + 0x38], 0\n"
    "  movdqa [rsp + 0x20 + 0x40], xmm0\n"
    "  movdqa [rsp + 0x20 + 0x50], xmm1\n"
    "  movdqa [rsp + 0x20 + 0x60], xmm2\n"
    "  movdqa [rsp + 0x20 + 0x70], xmm3\n"
    "  mov rcx, r10\n"
    "  lea rdx, [rsp + 0x20]\n"
    "  call SpecDispatchPre\n"
    "  mov r11, rax\n"
    "  mov rcx, [rsp + 0x20 + 0x00]\n"
    "  mov rdx, [rsp + 0x20 + 0x08]\n"
    "  mov r8,  [rsp + 0x20 + 0x10]\n"
    "  mov r9,  [rsp + 0x20 + 0x18]\n"
    "  movdqa xmm0, [rsp + 0x20 + 0x40]\n"
    "  movdqa xmm1, [rsp + 0x20 + 0x50]\n"
    "  movdqa xmm2, [rsp + 0x20 + 0x60]\n"
    "  movdqa xmm3, [rsp + 0x20 + 0x70]\n"
    "  add rsp, 0xA8\n"
    "  jmp r11\n"

    // InlinePost / PointerSlotPost entry: r10 = HookInstance*.
    // Snapshots Win64 args into HookFrame, lets SpecDispatchPostEnter push a
    // shadow-stack frame and replace the caller return address with
    // SpecSharedPostReturnStub, then restores args and tail-jumps to origFn.
    ".globl SpecSharedPostEntryStub\n"
    "SpecSharedPostEntryStub:\n"
    "  sub rsp, 0xA8\n"
    "  mov [rsp + 0x20 + 0x00], rcx\n"
    "  mov [rsp + 0x20 + 0x08], rdx\n"
    "  mov [rsp + 0x20 + 0x10], r8\n"
    "  mov [rsp + 0x20 + 0x18], r9\n"
    "  mov qword ptr [rsp + 0x20 + 0x20], 0\n"
    "  mov rax, [rsp + 0xA8]\n"
    "  mov [rsp + 0x20 + 0x28], rax\n"
    "  lea rax, [rsp + 0xD0]\n"
    "  mov [rsp + 0x20 + 0x30], rax\n"
    "  mov qword ptr [rsp + 0x20 + 0x38], 0\n"
    "  movdqa [rsp + 0x20 + 0x40], xmm0\n"
    "  movdqa [rsp + 0x20 + 0x50], xmm1\n"
    "  movdqa [rsp + 0x20 + 0x60], xmm2\n"
    "  movdqa [rsp + 0x20 + 0x70], xmm3\n"
    "  mov rcx, r10\n"
    "  lea rdx, [rsp + 0x20]\n"
    "  lea r8,  [rsp + 0xA8]\n"
    "  call SpecDispatchPostEnter\n"
    "  mov r11, rax\n"
    "  mov rcx, [rsp + 0x20 + 0x00]\n"
    "  mov rdx, [rsp + 0x20 + 0x08]\n"
    "  mov r8,  [rsp + 0x20 + 0x10]\n"
    "  mov r9,  [rsp + 0x20 + 0x18]\n"
    "  movdqa xmm0, [rsp + 0x20 + 0x40]\n"
    "  movdqa xmm1, [rsp + 0x20 + 0x50]\n"
    "  movdqa xmm2, [rsp + 0x20 + 0x60]\n"
    "  movdqa xmm3, [rsp + 0x20 + 0x70]\n"
    "  add rsp, 0xA8\n"
    "  jmp r11\n"

    // Post-hook return landing pad (entered when origFn executes `ret`).
    // Preserves rax and xmm0, runs SpecDispatchPostLeave to execute post-hook
    // logic and retrieve the original caller return address, then jumps back.
    ".globl SpecSharedPostReturnStub\n"
    "SpecSharedPostReturnStub:\n"
    "  sub rsp, 0x40\n"
    "  mov [rsp + 0x20], rax\n"
    "  movdqa [rsp + 0x30], xmm0\n"
    "  lea rcx, [rsp + 0x20]\n"
    "  lea rdx, [rsp + 0x30]\n"
    "  lea r8,  [rsp + 0x40]\n"
    "  call SpecDispatchPostLeave\n"
    "  mov r11, rax\n"
    "  mov rax, [rsp + 0x20]\n"
    "  movdqa xmm0, [rsp + 0x30]\n"
    "  add rsp, 0x40\n"
    "  jmp r11\n"

    // MidBranchGuard: entered from a per-hook thunk after `push rax; push rax;
    // movabs rax, mgInst`. Saves RFLAGS, all 16 GPRs into MidFrame, and
    // xmm0-xmm5, aligns rsp to 16 bytes for SpecDispatchMidGuard, writes the
    // chosen target (skipAddr or fallthroughAddr) into the top rax slot,
    // restores all registers/flags, and transfers control via `ret`.
    ".globl SpecSharedMidGuardStub\n"
    "SpecSharedMidGuardStub:\n"
    "  pushfq\n"
    "  push rbp\n"
    "  mov rbp, rsp\n"
    "  and rsp, -16\n"
    "  sub rsp, 0x100\n"
    "  movdqa [rsp + 0xA0], xmm0\n"
    "  movdqa [rsp + 0xB0], xmm1\n"
    "  movdqa [rsp + 0xC0], xmm2\n"
    "  movdqa [rsp + 0xD0], xmm3\n"
    "  movdqa [rsp + 0xE0], xmm4\n"
    "  movdqa [rsp + 0xF0], xmm5\n"
    "  mov [rsp + 0x20 + 0x58], r11\n"
    "  mov r11, [rbp + 0x18]\n"
    "  mov [rsp + 0x20 + 0x00], r11\n"
    "  mov [rsp + 0x20 + 0x08], rcx\n"
    "  mov [rsp + 0x20 + 0x10], rdx\n"
    "  mov [rsp + 0x20 + 0x18], rbx\n"
    "  lea r11, [rbp + 0x20]\n"
    "  mov [rsp + 0x20 + 0x20], r11\n"
    "  mov r11, [rbp + 0x00]\n"
    "  mov [rsp + 0x20 + 0x28], r11\n"
    "  mov [rsp + 0x20 + 0x30], rsi\n"
    "  mov [rsp + 0x20 + 0x38], rdi\n"
    "  mov [rsp + 0x20 + 0x40], r8\n"
    "  mov [rsp + 0x20 + 0x48], r9\n"
    "  mov [rsp + 0x20 + 0x50], r10\n"
    "  mov [rsp + 0x20 + 0x60], r12\n"
    "  mov [rsp + 0x20 + 0x68], r13\n"
    "  mov [rsp + 0x20 + 0x70], r14\n"
    "  mov [rsp + 0x20 + 0x78], r15\n"
    "  mov rcx, rax\n"
    "  lea rdx, [rsp + 0x20]\n"
    "  call SpecDispatchMidGuard\n"
    "  mov r11, [rbp + 0x18]\n"
    "  mov [rbp + 0x10], r11\n"
    "  mov [rbp + 0x18], rax\n"
    "  movdqa xmm0, [rsp + 0xA0]\n"
    "  movdqa xmm1, [rsp + 0xB0]\n"
    "  movdqa xmm2, [rsp + 0xC0]\n"
    "  movdqa xmm3, [rsp + 0xD0]\n"
    "  movdqa xmm4, [rsp + 0xE0]\n"
    "  movdqa xmm5, [rsp + 0xF0]\n"
    "  mov rcx, [rsp + 0x20 + 0x08]\n"
    "  mov rdx, [rsp + 0x20 + 0x10]\n"
    "  mov r8,  [rsp + 0x20 + 0x40]\n"
    "  mov r9,  [rsp + 0x20 + 0x48]\n"
    "  mov r10, [rsp + 0x20 + 0x50]\n"
    "  mov r11, [rsp + 0x20 + 0x58]\n"
    "  mov rsp, rbp\n"
    "  pop rbp\n"
    "  popfq\n"
    "  pop rax\n"
    "  ret\n"

    ".att_syntax prefix\n"
);

namespace mod::spec {
namespace {

void* AllocDispatchStub(HookInstance* inst, const void* sharedTarget) {
    auto* stub = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stub) return nullptr;

    // movabs r10, inst (10 bytes) + jmp qword ptr [rip+0] (14 bytes)
    stub[0] = 0x49;
    stub[1] = 0xBA;
    const uint64_t instAddr = reinterpret_cast<uint64_t>(inst);
    std::memcpy(stub + 2, &instAddr, sizeof(instAddr));
    hook::WriteAbsJmp(stub + 10, sharedTarget);
    FlushInstructionCache(GetCurrentProcess(), stub, 24);
    return stub;
}

bool ResolveSection(const SymbolSpec& sym, uint8_t** outStart, size_t* outSize) {
    const char* sec = sym.sectionName ? sym.sectionName : ".text";
    if (!sym.moduleName && std::strcmp(sec, ".xcode") == 0) {
        return hook::GetCodeSection(outStart, outSize);
    }
    return hook::GetModuleSection(sym.moduleName, sec, outStart, outSize);
}

bool ResolveOneSymbol(const SymbolSpec& sym, ResolvedSyms& resolved, uint32_t idx) {
    switch (sym.kind) {
        case SymKind::Pattern:
        case SymKind::PatternMasked: {
            if (resolved.addr[idx]) return true; // cache across deferred retries
            uint8_t* secStart = nullptr;
            size_t   secSize  = 0;
            if (!ResolveSection(sym, &secStart, &secSize)) return false;

            uint8_t* match = nullptr;
            if (sym.kind == SymKind::Pattern) {
                match = sym.safeScan
                    ? hook::FindPatternSafe(secStart, secSize, sym.pat, sym.patLen)
                    : hook::FindPattern(secStart, secSize, sym.pat, sym.patLen);
            } else {
                match = hook::FindPatternMasked(
                    secStart, secSize, sym.maskedPat, sym.patLen, sym.safeScan);
            }
            if (!match) return false;
            if (sym.minTailBytes > 0 &&
                static_cast<size_t>((secStart + secSize) - match) < sym.patLen + sym.minTailBytes) {
                return false;
            }
            if (sym.backOffset > 0 && match < secStart + sym.backOffset) {
                return false;
            }

            uint8_t* target = match - sym.backOffset;
            if (sym.checkCount >= 1 && target[0] != sym.checkByte0) return false;
            if (sym.checkCount >= 2 && target[1] != sym.checkByte1) return false;
            resolved.addr[idx] = target;
            return true;
        }
        case SymKind::Rel32From: {
            if (sym.baseSym >= kMaxSymbols || !resolved.addr[sym.baseSym]) return false;
            resolved.addr[idx] = hook::ResolveRel32(resolved.addr[sym.baseSym] + sym.offset);
            return resolved.addr[idx] != nullptr;
        }
        case SymKind::OffsetFrom: {
            if (sym.baseSym >= kMaxSymbols || !resolved.addr[sym.baseSym]) return false;
            resolved.addr[idx] = resolved.addr[sym.baseSym] + sym.offset;
            return true;
        }
        case SymKind::DerefChain: {
            if (sym.baseSym >= kMaxSymbols || !resolved.addr[sym.baseSym]) return false;
            uint8_t* cur = resolved.addr[sym.baseSym];
            for (uint32_t i = 0; i < sym.derefCount && i < kMaxDerefOps; ++i) {
                uint8_t* ptrAddr = cur + sym.derefOffs[i];
                if (!hook::IsReadableRegion(ptrAddr, sizeof(void*))) return false;
                cur = *reinterpret_cast<uint8_t* const*>(ptrAddr);
                if (!cur) return false;
            }
            uint8_t* finalAddr = cur + sym.offset;
            if (!hook::IsReadableRegion(finalAddr, sizeof(void*))) return false;
            resolved.addr[idx] = finalAddr;
            return true;
        }
        case SymKind::None:
        default:
            return false;
    }
}

bool TryResolveAndVerify(const GameSpec& spec, ResolvedSyms& resolved) {
    for (uint32_t i = 0; i < spec.symbolCount && i < kMaxSymbols; ++i) {
        if (!ResolveOneSymbol(spec.symbols[i], resolved, i)) {
            if (!spec.symbols[i].optional) return false;
        }
    }

    for (uint32_t i = 0; i < spec.assertCount && i < kMaxAsserts; ++i) {
        const AssertSpec& a = spec.asserts[i];
        if (a.symA >= kMaxSymbols || a.symB >= kMaxSymbols) return false;
        uint8_t* pa = resolved.addr[a.symA];
        uint8_t* pb = resolved.addr[a.symB];
        if (!pa || !pb) return false;

        if (a.kind == AssertKind::Equal) {
            if (pa != pb) return false;
        } else if (a.kind == AssertKind::DerefEqual) {
            if (!hook::IsReadableRegion(pa, sizeof(void*))) return false;
            if (*reinterpret_cast<void* const*>(pa) != pb) return false;
        }
    }
    return true;
}

bool InstallAllHooks(const GameSpec& spec, const ResolvedSyms& resolved) {
    for (uint32_t i = 0; i < spec.hookCount && i < kMaxHooks; ++i) {
        if (!InstallHook(spec.hooks[i], resolved)) {
            if (!spec.hooks[i].optional) return false;
        }
    }
    return true;
}

DWORD WINAPI DeferredWorker(LPVOID param) {
    const auto* spec = static_cast<const GameSpec*>(param);
    if (!spec) return 0;

    ResolvedSyms resolved{};
    for (uint32_t attempt = 0; attempt < spec->maxRetries; ++attempt) {
        if (TryResolveAndVerify(*spec, resolved)) {
            InstallAllHooks(*spec, resolved);
            return 0;
        }
        Sleep(spec->retryDelayMs);
    }
    return 0;
}

} // namespace

bool InstallHook(const HookSpec& spec, const ResolvedSyms& syms) {
    if (spec.targetSym >= kMaxSymbols) return false;
    uint8_t* target = syms.addr[spec.targetSym];
    if (!target) return false;

    if (!EnsureTls()) return false;

    switch (spec.kind) {
        case HookKind::StubReturnZero: {
            return hook::PatchAbsJmp(
                target, spec.patchLen, reinterpret_cast<const void*>(&SpecStubReturnZero));
        }
        case HookKind::InlinePre:
        case HookKind::InlinePost: {
            const LONG idx = InterlockedIncrement(&g_instanceCount) - 1;
            if (idx < 0 || idx >= static_cast<LONG>(kMaxInstances)) return false;

            HookInstance* inst = &g_instances[idx];
            inst->spec         = spec;
            inst->syms         = syms;

            const void* shared = (spec.kind == HookKind::InlinePre)
                ? reinterpret_cast<const void*>(&SpecSharedPreStub)
                : reinterpret_cast<const void*>(&SpecSharedPostEntryStub);
            void* stub = AllocDispatchStub(inst, shared);
            if (!stub) return false;

            if (!hook::InstallInlineHook(target, spec.patchLen, stub, &inst->origFn)) {
                VirtualFree(stub, 0, MEM_RELEASE);
                return false;
            }
            return true;
        }
        case HookKind::PointerSlotPost: {
            if (spec.expectedSym >= kMaxSymbols || !syms.addr[spec.expectedSym]) return false;

            const LONG idx = InterlockedIncrement(&g_instanceCount) - 1;
            if (idx < 0 || idx >= static_cast<LONG>(kMaxInstances)) return false;

            HookInstance* inst = &g_instances[idx];
            inst->spec         = spec;
            inst->syms         = syms;
            inst->origFn       = syms.addr[spec.expectedSym];

            void* stub = AllocDispatchStub(
                inst, reinterpret_cast<const void*>(&SpecSharedPostEntryStub));
            if (!stub) return false;

            auto* slot = reinterpret_cast<void* volatile*>(target);
            if (!hook::PatchPointerSlot(slot, inst->origFn, stub)) {
                VirtualFree(stub, 0, MEM_RELEASE);
                return false;
            }
            return true;
        }
        case HookKind::MidBranchGuard: {
            const MidGuardSpec& mg = spec.midGuard;
            if (mg.skipSym >= kMaxSymbols || mg.flagSym >= kMaxSymbols ||
                !syms.addr[mg.skipSym] || !syms.addr[mg.flagSym] ||
                spec.patchLen < 14 || mg.copyOffset + mg.copyLen > spec.patchLen ||
                mg.copyLen > 40) {
                return false;
            }

            const LONG idx = InterlockedIncrement(&g_midGuardCount) - 1;
            if (idx < 0 || idx >= static_cast<LONG>(kMaxMidGuards)) return false;

            MidGuardInstance* mgInst = &g_midGuards[idx];
            mgInst->spec             = mg;
            mgInst->skipAddr         = syms.addr[mg.skipSym];
            mgInst->fallthroughAddr  = target + spec.patchLen;
            mgInst->flagAddr         = syms.addr[mg.flagSym];

            auto* stub = static_cast<uint8_t*>(
                VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (!stub) return false;

            size_t p = 0;
            if (mg.copyLen > 0) {
                std::memcpy(stub + p, target + mg.copyOffset, mg.copyLen);
                p += mg.copyLen;
            }
            // push rax; push rax; movabs rax, mgInst; jmp [rip+0] -> SpecSharedMidGuardStub
            stub[p++] = 0x50;
            stub[p++] = 0x50;
            stub[p++] = 0x48;
            stub[p++] = 0xB8;
            const uint64_t instAddr = reinterpret_cast<uint64_t>(mgInst);
            std::memcpy(stub + p, &instAddr, sizeof(instAddr));
            p += sizeof(instAddr);
            hook::WriteAbsJmp(stub + p, reinterpret_cast<const void*>(&SpecSharedMidGuardStub));
            p += 14;

            FlushInstructionCache(GetCurrentProcess(), stub, p);
            if (!hook::PatchAbsJmp(target, spec.patchLen, stub)) {
                VirtualFree(stub, 0, MEM_RELEASE);
                return false;
            }
            return true;
        }
        case HookKind::None:
        default:
            return false;
    }
}

bool Install(const GameSpec& spec) {
    if (spec.exeName && !hook::IsHostExecutable(spec.exeName)) {
        return false;
    }
    if (!EnsureTls()) return false;

    if (spec.deferred) {
        HANDLE thread = CreateThread(
            nullptr, 0, &DeferredWorker, const_cast<GameSpec*>(&spec), 0, nullptr);
        if (!thread) return false;
        CloseHandle(thread);
        return true;
    }

    ResolvedSyms resolved{};
    if (!TryResolveAndVerify(spec, resolved)) {
        return false;
    }
    return InstallAllHooks(spec, resolved);
}

} // namespace mod::spec
