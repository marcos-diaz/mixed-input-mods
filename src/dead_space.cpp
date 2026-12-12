// Dead Space (2023) (`Dead Space.exe`, Frostbite) MKB movement-axis input hook.
// Hooks FUN_141cdd2a0 (EntryInputTranslator::update) to inject DirectInput left-stick
// X/Y floats into EntryInputState for EIAStrafe / EIAThrottle in Keyboard/Mouse mode,
// and blocks FUN_141ce5bf0 so InputMan does not natively poll the same DirectInput8 stick.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <windows.h>
#include <cstdint>
#include <cstring>

namespace mod::game {
namespace {

// `EntryInputTranslator::update(this, dt, outState, ...)` signature.
using EntryInputUpdateFn = void(__fastcall*)(
    void* translator,
    float dt,
    uint8_t* outEntryInputState,
    void* overrideState,
    uint8_t flag,
    uint64_t param6,
    void* filter);

// Resolves an EntryInputAction hash to its slot index (< 0xA0) in EntryInputState, or 0xFF if unmapped.
using ResolveActionIdxFn = uint32_t(__fastcall*)(uint32_t actionHash);

constexpr uint32_t kEiaThrottle = 0xE5A74AE0u; // +Forward / -Backward
constexpr uint32_t kEiaStrafe   = 0x403A2BDFu; // +Right   / -Left

EntryInputUpdateFn g_origEntryInputUpdate = nullptr; // Trampoline to original `EntryInputTranslator::update`
ResolveActionIdxFn g_resolveActionIdx     = nullptr; // Engine helper `ResolveEntryInputActionIndex`
uint32_t           g_throttleIdx          = 0xFFu;   // Lazily resolved slot index for `EIAThrottle`
uint32_t           g_strafeIdx            = 0xFFu;   // Lazily resolved slot index for `EIAStrafe`

// Unique 21-byte body sequence at FUN_141cdd2a0 + 0x6A in Dead Space.exe (.xcode RVA 0x1CDD30A).
// First 6 prologue instructions at FUN_141cdd2a0 (17 bytes) contain no RIP-relative operands:
//   40 55                   push rbp
//   41 54 / 41 55 / 41 56   push r12 / r13 / r14
//   41 57                   push r15
//   48 81 EC D0 01 00 00    sub rsp, 0x1d0
constexpr size_t  kEntryInputUpdateSigOffset = 0x6Au;
constexpr uint8_t kEntryInputUpdateSig[] = {
    0x48, 0x8D, 0x99, 0x20, 0x01, 0x00, 0x00,
    0x48, 0x89, 0x4D, 0x10,
    0x4C, 0x8B, 0xF9,
    0x4C, 0x89, 0x4D, 0x18,
    0x48, 0x8B, 0xCB
};

// Unique 51-byte hash-table lookup loop at FUN_141cd5430 + 0x30 in Dead Space.exe
// (.xcode RVA 0x1CD5460), used to resolve EntryInputAction hashes to slot indices at runtime.
constexpr size_t  kResolveActionIdxSigOffset = 0x30u;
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
// All 6 instructions contain no RIP-relative operands:
//   40 53                   push rbx
//   57                      push rdi
//   48 83 EC 38             sub rsp, 0x38
//   48 8B D9 / 48 8B FA     mov rbx, rcx / mov rdi, rdx
//   48 83 C1 14             add rcx, 0x14
constexpr uint8_t kEnumDiGamepadsSig[] = {
    0x40, 0x53, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x48,
    0x8B, 0xD9, 0x48, 0x8B, 0xFA, 0x48, 0x83, 0xC1,
    0x14
};

// Detour for InputMan's DirectInput8 enum callback; stops native DirectInput pad polling.
BOOL CALLBACK HookEnumDiGamepads(const void*, void*) {
    // Returning DIENUM_STOP prevents InputMan from opening our stick as an IPad.
    return FALSE;
}

// Locates `.xcode` in `Dead Space.exe` (where native game code lives), falling back to `.text`.
bool GetXcodeSection(uint8_t** outStart, size_t* outSize) {
    // Resolve the host executable base address and validate PE headers.
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    if (!base) return false;

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    // Scan PE section headers for `.xcode`.
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(sec[i].Name, ".xcode", 6) == 0 && sec[i].Misc.VirtualSize != 0) {
            *outStart = base + sec[i].VirtualAddress;
            *outSize  = sec[i].Misc.VirtualSize;
            return true;
        }
    }
    return hook::GetTextSection(outStart, outSize);
}

// Writes an analog float into EntryInputState slot `idx` and marks its device origin as Keyboard.
void InjectAxisAsKeyboard(uint8_t* state, uint32_t idx, float value) {
    // EntryInputState holds at most 0xA0 action slots.
    if (idx >= 0xA0u) return;

    // Respect the action-enabled bitmask at `+0xA00` so menus, cutscenes, and locked input stay gated.
    const auto* enabled = reinterpret_cast<const uint64_t*>(state + 0xA00);
    if (((enabled[idx >> 6u] >> (idx & 63u)) & 1ull) == 0ull) return;

    // Write the analog float value into the slot array at `+0x500`.
    *reinterpret_cast<float*>(state + 0x500 + static_cast<size_t>(idx) * 4u) = value;

    // Tag this slot's origin bit in the Keyboard mask (`+0xA18`) and clear Mouse (`+0xA2C`) / Pad (`+0xA40`).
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

// Detour for `EntryInputTranslator::update`; injects stick Y/X into throttle/strafe slots.
void __fastcall HookEntryInputUpdate(
    void* translator,
    float dt,
    uint8_t* outEntryInputState,
    void* overrideState,
    uint8_t flag,
    uint64_t param6,
    void* filter) {
    // Run the original translator first so KBM state and action-enabled masks are populated.
    g_origEntryInputUpdate(translator, dt, outEntryInputState, overrideState, flag, param6, filter);

    if (!outEntryInputState || !g_resolveActionIdx) {
        return;
    }

    // Poll the DirectInput left stick; leave WASD output untouched if centered.
    float stickX = 0.0f, stickY = 0.0f;
    if (!directinput::PollLeftStick(stickX, stickY)) {
        return;
    }

    // Lazily resolve the runtime slot indices for `EIAThrottle` and `EIAStrafe` once initialized.
    if (g_throttleIdx == 0xFFu) g_throttleIdx = g_resolveActionIdx(kEiaThrottle);
    if (g_strafeIdx == 0xFFu)   g_strafeIdx   = g_resolveActionIdx(kEiaStrafe);

    // Inject Y into throttle (+Forward) and X into strafe (+Right) tagged as Keyboard input.
    InjectAxisAsKeyboard(outEntryInputState, g_throttleIdx, stickY);
    InjectAxisAsKeyboard(outEntryInputState, g_strafeIdx, stickX);

    // Keep InputManager's active device (`+0xAC`) on Keyboard (2) unless Mouse (0) is already active.
    if (translator) {
        auto* inputMgr = *reinterpret_cast<uint8_t* const*>(
            static_cast<const uint8_t*>(translator) + 0x08);
        if (inputMgr) {
            auto* activeDev = reinterpret_cast<int32_t*>(inputMgr + 0xAC);
            if (*activeDev != 0) {
                *activeDev = 2;
            }
        }
    }
}

} // namespace

// Installs the Dead Space (2023) movement-axis hook and DirectInput enum blocker.
bool Install() {
    // Verify we are loaded inside `Dead Space.exe`.
    if (!hook::IsHostExecutable(L"Dead Space.exe")) {
        return false;
    }

    // Locate the `.xcode` code section to scan for target signatures.
    uint8_t* codeStart = nullptr;
    size_t   codeSize  = 0;
    if (!GetXcodeSection(&codeStart, &codeSize)) {
        return false;
    }

    // Scan for the mid-function signatures of `EntryInputTranslator::update` and `ResolveActionIdx`.
    uint8_t* updateMatch = hook::FindPattern(
        codeStart, codeSize, kEntryInputUpdateSig, sizeof(kEntryInputUpdateSig));
    uint8_t* resolveMatch = hook::FindPattern(
        codeStart, codeSize, kResolveActionIdxSig, sizeof(kResolveActionIdxSig));
    // Guard against missing matches or underflow when subtracting mid-function offsets.
    if (!updateMatch || !resolveMatch ||
        updateMatch < codeStart + kEntryInputUpdateSigOffset ||
        resolveMatch < codeStart + kResolveActionIdxSigOffset) {
        return false;
    }

    // Compute function prologues and sanity-check their leading opcodes before patching.
    uint8_t* target    = updateMatch - kEntryInputUpdateSigOffset;
    uint8_t* resolveFn = resolveMatch - kResolveActionIdxSigOffset;
    if (target[0] != 0x40 || target[1] != 0x55 ||
        resolveFn[0] != 0x48 || resolveFn[1] != 0x83) {
        return false;
    }

    g_resolveActionIdx = reinterpret_cast<ResolveActionIdxFn>(resolveFn);

    // Install a 17-byte inline trampoline on `EntryInputTranslator::update`.
    void* tramp = nullptr;
    if (!hook::InstallInlineHook(target, 17, reinterpret_cast<void*>(&HookEntryInputUpdate), &tramp)) {
        return false;
    }

    g_origEntryInputUpdate = reinterpret_cast<EntryInputUpdateFn>(tramp);

    // Optionally stub InputMan's DirectInput8 enum callback so the game does not double-poll the stick.
    if (uint8_t* enumCb = hook::FindPattern(
            codeStart, codeSize, kEnumDiGamepadsSig, sizeof(kEnumDiGamepadsSig))) {
        void* unusedTramp = nullptr;
        hook::InstallInlineHook(enumCb, 17, reinterpret_cast<void*>(&HookEnumDiGamepads), &unusedTramp);
    }

    return true;
}

} // namespace mod::game
