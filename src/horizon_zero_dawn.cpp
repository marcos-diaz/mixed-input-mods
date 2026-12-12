// Horizon Zero Dawn Remastered (`HorizonZeroDawnRemastered.exe`, Decima / Nixxes) MKB input hook.
// Hooks FUN_14014c460 (MKB poll) to inject DirectInput left-stick X/Y floats into `outState[0..1]`,
// and guards the KBM WASD overwrite branches in FUN_140b4b760 (on-foot) and FUN_140f17d40 (mount)
// so non-zero analog stick vectors returned by FUN_141165ef0 are preserved while WASD still works.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>

namespace mod::game {
namespace {

using MkbPollFn = void(__fastcall*)(void* nxInputImpl, int deviceIndex, uint8_t* outState);

MkbPollFn g_origMkbPoll = nullptr;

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
//   C5 78 10 08       vmovups xmm9, xmmword ptr [rax]       (+7..+10)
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
//   C5 F9 7F 44 24 20 vmovdqa xmmword ptr [rsp+0x20], xmm0  (+11..+16)
//   0F 84 E4 00 00 00 jz +0xE4 (skip WASD overwrite)        (+17..+22, rel32 at +19)
constexpr uint8_t kMountWasdSig[] = {
    0x44, 0x38, 0x2D, 0xCB, 0xDD, 0xA8, 0x08,
    0xC5, 0xF8, 0x10, 0x00,
    0xC5, 0xF9, 0x7F, 0x44, 0x24, 0x20,
    0x0F, 0x84, 0xE4, 0x00, 0x00, 0x00
};

void __fastcall HookMkbPoll(void* nxInputImpl, int deviceIndex, uint8_t* outState) {
    g_origMkbPoll(nxInputImpl, deviceIndex, outState);

    float stickX = 0.0f, stickY = 0.0f;
    if (deviceIndex == 0 && outState && directinput::PollLeftStick(stickX, stickY)) {
        auto* moveXY = reinterpret_cast<float*>(outState);
        moveXY[0] = stickX;
        moveXY[1] = stickY;
    }
}

} // namespace
} // namespace mod::game

extern "C" {

__attribute__((used)) const uint8_t* g_hzdIsMkbActive       = nullptr;
__attribute__((used)) const uint8_t* g_hzdOnFootSkip        = nullptr;
__attribute__((used)) const uint8_t* g_hzdOnFootFallthrough = nullptr;
__attribute__((used)) const uint8_t* g_hzdMountSkip         = nullptr;
__attribute__((used)) const uint8_t* g_hzdMountFallthrough  = nullptr;

void HzdOnFootWasdStub();
void HzdMountWasdStub();

} // extern "C"

// Mid-function non-clobbering WASD branch guards:
// Replay the stolen AVX vector load/store, skip the WASD overwrite if the analog stick
// Vec2 at `[rax]` is non-zero (ignoring sign bit) or if KBM mode is inactive, otherwise
// fall through into the WASD path.
__asm__(
    ".intel_syntax noprefix\n"
    ".text\n"

    ".globl HzdOnFootWasdStub\n"
    "HzdOnFootWasdStub:\n"
    "  vmovups xmm9, xmmword ptr [rax]\n"
    "  push rcx\n"
    "  mov ecx, dword ptr [rax]\n"
    "  or  ecx, dword ptr [rax + 4]\n"
    "  and ecx, 0x7FFFFFFF\n"
    "  pop rcx\n"
    "  jnz 1f\n"
    "  push rax\n"
    "  mov rax, qword ptr [rip + g_hzdIsMkbActive]\n"
    "  movzx edx, byte ptr [rax]\n"
    "  pop rax\n"
    "  test dl, dl\n"
    "  jz 1f\n"
    "  jmp qword ptr [rip + g_hzdOnFootFallthrough]\n"
    "1:\n"
    "  jmp qword ptr [rip + g_hzdOnFootSkip]\n"

    ".globl HzdMountWasdStub\n"
    "HzdMountWasdStub:\n"
    "  vmovups xmm0, xmmword ptr [rax]\n"
    "  vmovdqa xmmword ptr [rsp + 0x20], xmm0\n"
    "  push rcx\n"
    "  mov ecx, dword ptr [rax]\n"
    "  or  ecx, dword ptr [rax + 4]\n"
    "  and ecx, 0x7FFFFFFF\n"
    "  pop rcx\n"
    "  jnz 1f\n"
    "  push rax\n"
    "  mov rax, qword ptr [rip + g_hzdIsMkbActive]\n"
    "  cmp byte ptr [rax], r13b\n"
    "  pop rax\n"
    "  jz 1f\n"
    "  jmp qword ptr [rip + g_hzdMountFallthrough]\n"
    "1:\n"
    "  jmp qword ptr [rip + g_hzdMountSkip]\n"

    ".att_syntax prefix\n"
);

namespace mod::game {

bool Install() {
    if (!hook::IsHostExecutable(L"HorizonZeroDawnRemastered.exe")) return false;

    uint8_t* textStart = nullptr;
    size_t   textSize  = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) return false;

    uint8_t* mkbPoll    = hook::FindPattern(textStart, textSize, kMkbPollSig, sizeof(kMkbPollSig));
    uint8_t* onFootSite = hook::FindPattern(textStart, textSize, kOnFootWasdSig, sizeof(kOnFootWasdSig));
    uint8_t* mountSite  = hook::FindPattern(textStart, textSize, kMountWasdSig, sizeof(kMountWasdSig));
    if (!mkbPoll || !onFootSite || !mountSite) return false;

    const uint8_t* isMkbOnFoot = hook::ResolveRel32(onFootSite + 3);
    const uint8_t* isMkbMount  = hook::ResolveRel32(mountSite + 3);
    if (!isMkbOnFoot || isMkbOnFoot != isMkbMount) return false;

    g_hzdIsMkbActive       = isMkbOnFoot;
    g_hzdOnFootSkip        = hook::ResolveRel32(onFootSite + 15);
    g_hzdOnFootFallthrough = onFootSite + sizeof(kOnFootWasdSig);
    g_hzdMountSkip         = hook::ResolveRel32(mountSite + 19);
    g_hzdMountFallthrough  = mountSite + sizeof(kMountWasdSig);

    void* tramp = nullptr;
    if (!hook::InstallInlineHook(mkbPoll, 15, reinterpret_cast<void*>(&HookMkbPoll), &tramp)) {
        return false;
    }
    g_origMkbPoll = reinterpret_cast<MkbPollFn>(tramp);

    return hook::PatchAbsJmp(onFootSite, sizeof(kOnFootWasdSig), reinterpret_cast<const void*>(&HzdOnFootWasdStub)) &&
           hook::PatchAbsJmp(mountSite,  sizeof(kMountWasdSig),  reinterpret_cast<const void*>(&HzdMountWasdStub));
}

} // namespace mod::game
