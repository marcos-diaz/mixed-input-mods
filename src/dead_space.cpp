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

// void __fastcall EntryInputTranslator::update(
//     EntryInputTranslator* this, float dt, EntryInputState* outState, ...)
using EntryInputUpdateFn = void(__fastcall*)(
    void* translator,
    float dt,
    uint8_t* outEntryInputState,
    void* overrideState,
    uint8_t flag,
    uint64_t param6,
    void* filter);

// uint32_t __fastcall ResolveEntryInputActionIndex(uint32_t actionHash)
// Returns the action slot index (< 0xA0) in EntryInputState, or 0xFF if unmapped.
using ResolveActionIdxFn = uint32_t(__fastcall*)(uint32_t actionHash);

constexpr uint32_t kEiaThrottle = 0xE5A74AE0u; // +Forward / -Backward
constexpr uint32_t kEiaStrafe   = 0x403A2BDFu; // +Right   / -Left

EntryInputUpdateFn g_origEntryInputUpdate = nullptr;
ResolveActionIdxFn g_resolveActionIdx     = nullptr;
uint32_t           g_throttleIdx          = 0xFFu;
uint32_t           g_strafeIdx            = 0xFFu;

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

// Detour for InputMan's DirectInput8 game-controller enumeration callback (FUN_141ce5bf0).
// Returns DIENUM_STOP so Dead Space does not natively open and poll the same non-XInput
// DirectInput8 stick as an IPad (which would feed right-stick aim axes and flip to Pad mode),
// while leaving XInput controllers, keyboard, mouse, and our own polling unaffected.
BOOL CALLBACK HookEnumDiGamepads(const void*, void*) {
    return FALSE;
}

// Locates the main executable `.xcode` section of `Dead Space.exe`.
// Dead Space stores its native game code in `.xcode` (while `.text1` is a 4 KB Denuvo stub),
// so this scans the PE64 section headers for `.xcode` and falls back to `hook::GetTextSection`.
bool GetXcodeSection(uint8_t** outStart, size_t* outSize) {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    if (!base) return false;

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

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

// Writes an analog float into EntryInputState slot `idx` and tags its origin as Keyboard (2).
// Respects the action-enabled bitmask at `+0xA00` (menus, cutscenes, locked input), writes the
// float at `+0x500 + idx*4`, and updates the per-device origin bitmasks (`+0xA18` Keyboard,
// `+0xA2C` Mouse, `+0xA40` Pad) matching FUN_141cdc9d0.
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

// Detour for EntryInputTranslator::update (FUN_141cdd2a0).
// Calls the original translator first so keyboard/mouse state and action-enabled masks are
// populated, then polls the DirectInput left stick and injects `(stickY, stickX)` into
// `EIAThrottle` and `EIAStrafe` while keeping InputManager's active device (`+0xAC`) on MKB.
void __fastcall HookEntryInputUpdate(
    void* translator,
    float dt,
    uint8_t* outEntryInputState,
    void* overrideState,
    uint8_t flag,
    uint64_t param6,
    void* filter) {
    g_origEntryInputUpdate(translator, dt, outEntryInputState, overrideState, flag, param6, filter);

    if (!outEntryInputState || !g_resolveActionIdx) {
        return;
    }

    float stickX = 0.0f, stickY = 0.0f;
    if (!directinput::PollLeftStick(stickX, stickY)) {
        return;
    }

    if (g_throttleIdx == 0xFFu) g_throttleIdx = g_resolveActionIdx(kEiaThrottle);
    if (g_strafeIdx == 0xFFu)   g_strafeIdx   = g_resolveActionIdx(kEiaStrafe);

    InjectAxisAsKeyboard(outEntryInputState, g_throttleIdx, stickY);
    InjectAxisAsKeyboard(outEntryInputState, g_strafeIdx, stickX);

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

// Installs the Dead Space (2023) MKB movement-axis hooks during DLL startup.
// Verifies the host executable is `Dead Space.exe`, locates its `.xcode` section, resolves
// FUN_141cd5430 and FUN_141cdd2a0, installs a 17-byte inline trampoline to `HookEntryInputUpdate`,
// and detours FUN_141ce5bf0 to `HookEnumDiGamepads` to block native DirectInput8 pad polling.
bool Install() {
    if (!hook::IsHostExecutable(L"Dead Space.exe")) {
        return false;
    }

    uint8_t* codeStart = nullptr;
    size_t   codeSize  = 0;
    if (!GetXcodeSection(&codeStart, &codeSize)) {
        return false;
    }

    uint8_t* updateMatch = hook::FindPattern(
        codeStart, codeSize, kEntryInputUpdateSig, sizeof(kEntryInputUpdateSig));
    uint8_t* resolveMatch = hook::FindPattern(
        codeStart, codeSize, kResolveActionIdxSig, sizeof(kResolveActionIdxSig));
    if (!updateMatch || !resolveMatch ||
        updateMatch < codeStart + kEntryInputUpdateSigOffset ||
        resolveMatch < codeStart + kResolveActionIdxSigOffset) {
        return false;
    }

    uint8_t* target    = updateMatch - kEntryInputUpdateSigOffset;
    uint8_t* resolveFn = resolveMatch - kResolveActionIdxSigOffset;
    if (target[0] != 0x40 || target[1] != 0x55 ||
        resolveFn[0] != 0x48 || resolveFn[1] != 0x83) {
        return false;
    }

    g_resolveActionIdx = reinterpret_cast<ResolveActionIdxFn>(resolveFn);

    void* tramp = nullptr;
    if (!hook::InstallInlineHook(target, 17, reinterpret_cast<void*>(&HookEntryInputUpdate), &tramp)) {
        return false;
    }

    g_origEntryInputUpdate = reinterpret_cast<EntryInputUpdateFn>(tramp);

    if (uint8_t* enumCb = hook::FindPattern(
            codeStart, codeSize, kEnumDiGamepadsSig, sizeof(kEnumDiGamepadsSig))) {
        void* unusedTramp = nullptr;
        hook::InstallInlineHook(enumCb, 17, reinterpret_cast<void*>(&HookEnumDiGamepads), &unusedTramp);
    }

    return true;
}

} // namespace mod::game
