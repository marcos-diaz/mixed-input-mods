// PRAGMATA (`PRAGMATA.exe`, RE Engine) MKB movement-stick input hook.
// Patches only the runtime heap vtable slot (+0x78) of KeyboardKeyVec2Element.getValue
// (FUN_144fe0640) after TDB initialization — modifying zero bytes of `.xcode` — to inject
// DirectInput left-stick X/Y floats while keeping HID input/UI mode on Keyboard/Mouse.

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

// `KeyboardKeyVec2Element.getValue(out, vmCtx, self, device)` virtual method signature.
using GetValueFn = void*(__fastcall*)(void* out, void* vmCtx, void* self, void* device);

GetValueFn g_origGetValue = nullptr; // Original `KeyboardKeyVec2Element.getValue` before vtable swap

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

// Vtable detour for `KeyboardKeyVec2Element.getValue`; scales and writes analog left-stick X/Y.
void* __fastcall HookGetValue(void* out, void* vmCtx, void* self, void* device) {
    // Run the original getter first so WASD and KBM device state remain intact.
    void* ret = g_origGetValue(out, vmCtx, self, device);

    // Poll the DirectInput left stick and apply this element's per-binding scale (`self + 0x18`).
    float sx = 0.0f, sy = 0.0f;
    if (ret && self && directinput::PollLeftStick(sx, sy)) {
        float scale = 1.0f;
        std::memcpy(&scale, static_cast<const uint8_t*>(self) + 0x18, sizeof(scale));
        auto* xy = static_cast<float*>(ret);
        xy[0] = sx * scale;
        xy[1] = sy * scale;
    }

    return ret;
}

// Deferred worker thread that waits for RE Engine TDB init and swaps the heap vtable slot.
DWORD WINAPI InstallWorker(LPVOID) {
    uint8_t* typeDefSlot = nullptr; // Cached address of `_DAT_14b94cd50` (`RETypeDefinition**`)
    uint8_t* origGetVal  = nullptr; // Cached address of `KeyboardKeyVec2Element.getValue`

    for (uint32_t attempt = 0; attempt < 2400; ++attempt) {
        // Scan `.xcode` safely (skipping unreadable pages) until both symbols are resolved.
        if (!typeDefSlot || !origGetVal) {
            uint8_t* codeStart = nullptr;
            size_t   codeSize  = 0;
            if (hook::GetCodeSection(&codeStart, &codeSize)) {
                if (!typeDefSlot) {
                    if (uint8_t* hit = hook::FindPatternSafe(
                            codeStart, codeSize, kTypeDefRefSig, sizeof(kTypeDefRefSig));
                        hit && static_cast<size_t>((codeStart + codeSize) - hit) >=
                                   sizeof(kTypeDefRefSig) + 4) {
                        // Decode the trailing `rel32` pointing to `KeyboardKeyVec2Element`'s `RETypeDefinition*`.
                        typeDefSlot = hook::ResolveRel32(hit + sizeof(kTypeDefRefSig));
                    }
                }
                if (!origGetVal) {
                    origGetVal = hook::FindPatternSafe(
                        codeStart, codeSize, kGetValueSig, sizeof(kGetValueSig));
                }
            }
        }

        // Follow `*typeDefSlot -> vtable (+0x40) -> slot (+0x78)` and swap once it points to `origGetVal`.
        if (typeDefSlot && origGetVal && hook::IsReadableRegion(typeDefSlot, sizeof(void*))) {
            auto* typeDef = *reinterpret_cast<uint8_t* const*>(typeDefSlot);
            if (typeDef && hook::IsReadableRegion(typeDef + 0x40, sizeof(void*))) {
                auto* vtable = *reinterpret_cast<uint8_t* const*>(typeDef + 0x40);
                if (vtable && hook::IsReadableRegion(vtable + 0x78, sizeof(void*))) {
                    auto* slot = reinterpret_cast<void* volatile*>(vtable + 0x78);
                    if (*slot == origGetVal) {
                        g_origGetValue = reinterpret_cast<GetValueFn>(origGetVal);
                        hook::PatchPointerSlot(
                            slot, origGetVal, reinterpret_cast<void*>(&HookGetValue));
                        return 0;
                    }
                }
            }
        }
        Sleep(50);
    }
    return 0;
}

} // namespace

// Verifies `PRAGMATA.exe` and spawns the deferred TDB vtable-hook worker thread.
bool Install() {
    if (!hook::IsHostExecutable(L"PRAGMATA.exe")) return false;

    // TDB vtables are allocated on the heap after startup, so poll asynchronously on a worker thread.
    HANDLE hThread = CreateThread(nullptr, 0, &InstallWorker, nullptr, 0, nullptr);
    if (!hThread) return false;
    CloseHandle(hThread);
    return true;
}

} // namespace mod::game
