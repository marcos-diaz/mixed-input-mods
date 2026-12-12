// Metro Exodus (`MetroExodus.exe`, 4A Engine) KBM movement-axis input hook.
// Hooks `cplayer` movement-bit preparation (`FUN_1404ada30`, called only for the local player
// during active unpaused gameplay) and injects DirectInput8 left-stick axes directly into
// `cplayer::on_joystick_move` (`FUN_1404aa880`), bypassing `FUN_140246660` so the HUD stays in KBM mode.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"

#include <cstdint>

namespace mod::game {
namespace {

// `cplayer` per-frame movement-bit evaluation signature (`FUN_1404ada30`, called from `FUN_140365a40`).
using PrepareMoveBitsFn = void(__fastcall*)(
    void* player,
    uint32_t moveBits,
    uint32_t* outMoveBits,
    float unused4,
    uint32_t* outJumpFlag);

// `cplayer::on_joystick_move` signature (`FUN_1404aa880`, `uinput_receiver` vtable `+0x20`).
using PlayerOnJoystickMoveFn = uint8_t(__fastcall*)(
    void* receiver,
    float leftX,
    float leftY,
    float rightX,
    float rightY,
    float leftTrigger,
    float rightTrigger,
    float aux7,
    float aux8);

// `cplayer` field offsets verified in `FUN_14035b9a0`, `FUN_1403147b4`, and `FUN_140365a40`.
constexpr size_t kPlayerReceiverOff = 0x1270; // Embedded `uinput_receiver` subobject (`0x24e * 8`)
constexpr size_t kPlayerMoveBitsOff = 0x1B84; // `uint32_t` movement/walk bitmask updated by `FUN_1404aa880`

// Exact stolen prologue length of `FUN_1404ada30` (15 bytes >= 14, zero RIP-relative instructions):
//   48 89 5C 24 08  mov [rsp+0x08], rbx
//   48 89 6C 24 10  mov [rsp+0x10], rbp
//   48 89 74 24 18  mov [rsp+0x18], rsi
constexpr size_t kPrepareMoveBitsPatchLen = 15;

PrepareMoveBitsFn      g_origPrepareMoveBits  = nullptr; // Trampoline to original `FUN_1404ada30`
PlayerOnJoystickMoveFn g_playerOnJoystickMove = nullptr; // Target `cplayer::on_joystick_move`
bool                   g_stickWasActive       = false;   // Tracks whether a zero-clear frame is pending

// Unique 49-byte prologue of `FUN_1404ada30` (RVA 0x4ADA30, zero RIP-relative instructions).
constexpr uint8_t kPrepareMoveBitsSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x08,                               // mov [rsp+0x08], rbx
    0x48, 0x89, 0x6C, 0x24, 0x10,                               // mov [rsp+0x10], rbp
    0x48, 0x89, 0x74, 0x24, 0x18,                               // mov [rsp+0x18], rsi
    0x57,                                                       // push rdi
    0x48, 0x83, 0xEC, 0x30,                                     // sub rsp, 0x30
    0x0F, 0x29, 0x74, 0x24, 0x20,                               // movaps [rsp+0x20], xmm6
    0x49, 0x8B, 0xF8,                                           // mov rdi, r8
    0x8B, 0xF2,                                                 // mov esi, edx
    0x48, 0x8B, 0xD9,                                           // mov rbx, rcx
    0xF6, 0xC2, 0x40,                                           // test dl, 0x40
    0x75, 0x0B,                                                 // jnz +0x0b
    0x48, 0x8B, 0x44, 0x24, 0x60,                               // mov rax, [rsp+0x60]
    0xC7, 0x00, 0x00, 0x00, 0x00, 0x00                          // mov dword ptr [rax], 0
};

// Unique 41-byte prologue of `cplayer::on_joystick_move` (`FUN_1404aa880`, RVA 0x4AA880).
constexpr uint8_t kPlayerOnJoystickMoveSig[] = {
    0x48, 0x8B, 0xC4,                                           // mov rax, rsp
    0xF3, 0x0F, 0x11, 0x50, 0x18,                               // movss [rax+0x18], xmm2
    0xF3, 0x0F, 0x11, 0x48, 0x10,                               // movss [rax+0x10], xmm1
    0x53,                                                       // push rbx
    0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00,                   // sub rsp, 0xb0
    0x0F, 0x29, 0x70, 0xD8,                                     // movaps [rax-0x28], xmm6
    0x48, 0x8B, 0xD9,                                           // mov rbx, rcx
    0x0F, 0x29, 0x78, 0xC8,                                     // movaps [rax-0x38], xmm7
    0x44, 0x0F, 0x29, 0x48, 0xA8,                               // movaps [rax-0x58], xmm9
    0x44, 0x0F, 0x28, 0xCB                                      // movaps xmm9, xmm3
};

// Inline detour for `FUN_1404ada30`; updates `cplayer` analog movement before `FUN_1404adbd0` runs.
void __fastcall HookPrepareMoveBits(
    void* player,
    uint32_t moveBits,
    uint32_t* outMoveBits,
    float unused4,
    uint32_t* outJumpFlag) {
    // Only inject when we have valid player and target pointers.
    if (player && g_playerOnJoystickMove) {
        auto* base = static_cast<uint8_t*>(player);
        void* receiver = base + kPlayerReceiverOff;

        // Poll the DirectInput left stick clamped to a unit circle (`+X = Right`, `+Y = Forward`).
        float sx = 0.0f, sy = 0.0f;
        if (directinput::PollLeftStickClamped(sx, sy)) {
            // Inject left-stick movement with zeroed right-stick/triggers so mouse aim and KBM HUD stay untouched.
            g_playerOnJoystickMove(receiver, sx, sy, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f);
            g_stickWasActive = true;
            // Reload the updated `cplayer + 0x1b84` bitmask so movement applies on the current frame.
            moveBits = *reinterpret_cast<const uint32_t*>(base + kPlayerMoveBitsOff);
        } else if (g_stickWasActive) {
            // Send one zeroed frame on release so `cplayer` clears its analog/walk bits and restores WASD.
            g_playerOnJoystickMove(receiver, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f);
            g_stickWasActive = false;
            // Reload `cplayer + 0x1b84` after clearing stick movement bits.
            moveBits = *reinterpret_cast<const uint32_t*>(base + kPlayerMoveBitsOff);
        }
    }

    // Forward to the original movement-bit preparation function.
    g_origPrepareMoveBits(player, moveBits, outMoveBits, unused4, outJumpFlag);
}

} // namespace

// Locates `FUN_1404ada30` and `cplayer::on_joystick_move` in `MetroExodus.exe` and installs the inline hook.
bool Install() {
    // Ensure we are injected into `MetroExodus.exe` (skip launchers or unrelated host processes).
    if (!hook::IsHostExecutable(L"MetroExodus.exe")) return false;

    // Locate the host executable's `.text` section for signature scanning.
    uint8_t* textStart = nullptr;
    size_t   textSize  = 0;
    if (!hook::GetTextSection(&textStart, &textSize)) return false;

    // Scan for `FUN_1404ada30` (movement-bit preparation) and `FUN_1404aa880` (`cplayer::on_joystick_move`).
    uint8_t* prepareMove = hook::FindPattern(
        textStart, textSize, kPrepareMoveBitsSig, sizeof(kPrepareMoveBitsSig));
    uint8_t* playerMove = hook::FindPattern(
        textStart, textSize, kPlayerOnJoystickMoveSig, sizeof(kPlayerOnJoystickMoveSig));
    if (!prepareMove || !playerMove) return false;

    // Store the resolved `cplayer::on_joystick_move` pointer before activating the detour.
    g_playerOnJoystickMove = reinterpret_cast<PlayerOnJoystickMoveFn>(playerMove);

    // Install the 15-byte inline trampoline on `FUN_1404ada30`.
    void* trampoline = nullptr;
    if (!hook::InstallInlineHook(
            prepareMove, kPrepareMoveBitsPatchLen, reinterpret_cast<void*>(&HookPrepareMoveBits), &trampoline)) {
        return false;
    }
    g_origPrepareMoveBits = reinterpret_cast<PrepareMoveBitsFn>(trampoline);
    return true;
}

} // namespace mod::game
