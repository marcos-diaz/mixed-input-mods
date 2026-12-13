// DUSK & DUSK HD (`Dusk.exe`, Unity 2018.2 / 2018.4 Mono) MKB movement-stick input hook.
// Hooks UnityPlayer.dll scripting_add_internal_call to zero native "joystick*" Input icalls
// (preventing camera/movement drift and HUD mode switching) and inject padInput during
// MyControllerScript::Update, plus swaps UnityPlayer's mono_runtime_invoke slot for FixedUpdate.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"
#include "headers/unity.h"

#include <cstdint>
#include <cstring>

namespace mod::game {
namespace {

// `UnityEngine.Input` native icall signatures.
using GetKeyIntFn = uint8_t(__fastcall*)(int32_t keyCode);
using GetAxisFn   = float(__fastcall*)(void* monoStr);
using GetButtonFn = uint8_t(__fastcall*)(void* monoStr);

GetKeyIntFn         g_origGetKeyInt  = nullptr; // Original `UnityEngine.Input::GetKeyInt`
GetAxisFn           g_origGetAxis    = nullptr; // Original `UnityEngine.Input::GetAxis`
GetAxisFn           g_origGetAxisRaw = nullptr; // Original `UnityEngine.Input::GetAxisRaw`
GetButtonFn         g_origGetBtn     = nullptr; // Original `UnityEngine.Input::GetButton`
GetButtonFn         g_origGetBtnDown = nullptr; // Original `UnityEngine.Input::GetButtonDown`
GetButtonFn         g_origGetBtnUp   = nullptr; // Original `UnityEngine.Input::GetButtonUp`
unity::MonoInvokeFn g_origMonoInvoke = nullptr; // Original `mono_runtime_invoke`

void *g_mcUpdate = nullptr, *g_mcFixed = nullptr; // Reflected `MyControllerScript::{Update,FixedUpdate}`

// Runtime-reflected managed field byte offsets (differ between Base DUSK and DUSK HD).
struct {
    uint32_t mcPad, mcIm, mcIgm;
    uint32_t imEnable, igmPaused, igmFocus;
} g_off{};

// Cross-hook handoff from `MyControllerScript::Update` to its first `GetKeyInt` call.
uint8_t* g_updTarget = nullptr;
float    g_updX = 0.0f, g_updY = 0.0f;

// Checks whether a managed string starts with `"joystick"`.
bool IsJoystickMonoString(void* monoStr) {
    return unity::ManagedStringStartsWith(monoStr, L"joystick", 8);
}

// First `GetKeyInt` inside `MyControllerScript::Update` runs right after `padInput` is zeroed (IL_011E).
uint8_t __fastcall HookGetKeyInt(int32_t keyCode) {
    // Inject staged analog `padInput` once before SuperHot, crouch-slide, and headbob checks read it.
    if (g_updTarget) {
        auto* pad = reinterpret_cast<float*>(g_updTarget + g_off.mcPad);
        pad[0] = g_updX;
        pad[1] = g_updY;
        g_updTarget = nullptr;
    }
    return g_origGetKeyInt(keyCode);
}

// Zeroes native `"joystick*"` queries so Unity doesn't drift camera/movement or flip HUD mode.
float __fastcall HookGetAxis(void* s)      { return IsJoystickMonoString(s) ? 0.0f : g_origGetAxis(s); }
float __fastcall HookGetAxisRaw(void* s)   { return IsJoystickMonoString(s) ? 0.0f : g_origGetAxisRaw(s); }
uint8_t __fastcall HookGetBtn(void* s)     { return IsJoystickMonoString(s) ? 0 : g_origGetBtn(s); }
uint8_t __fastcall HookGetBtnDown(void* s) { return IsJoystickMonoString(s) ? 0 : g_origGetBtnDown(s); }
uint8_t __fastcall HookGetBtnUp(void* s)   { return IsJoystickMonoString(s) ? 0 : g_origGetBtnUp(s); }

// Filters Unity icall registrations to wrap `UnityEngine.Input::{GetKeyInt,GetAxis*,GetButton*}`.
void* FilterIcall(const char* name, void* func) {
    if      (std::strcmp(name, "UnityEngine.Input::GetKeyInt")     == 0) { g_origGetKeyInt  = reinterpret_cast<GetKeyIntFn>(func); return reinterpret_cast<void*>(&HookGetKeyInt); }
    else if (std::strcmp(name, "UnityEngine.Input::GetAxis")       == 0) { g_origGetAxis    = reinterpret_cast<GetAxisFn>(func);   return reinterpret_cast<void*>(&HookGetAxis); }
    else if (std::strcmp(name, "UnityEngine.Input::GetAxisRaw")    == 0) { g_origGetAxisRaw = reinterpret_cast<GetAxisFn>(func);   return reinterpret_cast<void*>(&HookGetAxisRaw); }
    else if (std::strcmp(name, "UnityEngine.Input::GetButton")     == 0) { g_origGetBtn     = reinterpret_cast<GetButtonFn>(func); return reinterpret_cast<void*>(&HookGetBtn); }
    else if (std::strcmp(name, "UnityEngine.Input::GetButtonDown") == 0) { g_origGetBtnDown = reinterpret_cast<GetButtonFn>(func); return reinterpret_cast<void*>(&HookGetBtnDown); }
    else if (std::strcmp(name, "UnityEngine.Input::GetButtonUp")   == 0) { g_origGetBtnUp   = reinterpret_cast<GetButtonFn>(func); return reinterpret_cast<void*>(&HookGetBtnUp); }
    return func;
}

// Detour for UnityPlayer's `mono_runtime_invoke` handling `MyControllerScript::{FixedUpdate,Update}`.
void* __fastcall HookMonoInvoke(void* method, void* obj, void** params, void** exc) {
    if (auto* self = static_cast<uint8_t*>(obj)) {
        float sx = 0.0f, sy = 0.0f;
        if (method == g_mcFixed) {
            // During FixedUpdate, temporarily enable controller movement while unpaused, then restore KBM flags.
            auto* im  = *reinterpret_cast<uint8_t**>(self + g_off.mcIm);
            auto* igm = *reinterpret_cast<uint8_t**>(self + g_off.mcIgm);
            if (im && igm && *(igm + g_off.igmPaused) == 0 && directinput::PollLeftStickClamped(sx, sy)) {
                const uint8_t prevEn = *(im + g_off.imEnable), prevFoc = *(igm + g_off.igmFocus);
                auto* pad = reinterpret_cast<float*>(self + g_off.mcPad);
                pad[0] = sx;
                pad[1] = sy;
                *(im + g_off.imEnable) = *(igm + g_off.igmFocus) = 1;
                void* ret = g_origMonoInvoke(method, obj, params, exc);
                *(im + g_off.imEnable) = prevEn;
                *(igm + g_off.igmFocus) = prevFoc;
                return ret;
            }
        } else if (method == g_mcUpdate) {
            // During Update, stage `(sx, sy)` for `HookGetKeyInt` and re-write `padInput` after return.
            auto* igm = *reinterpret_cast<uint8_t**>(self + g_off.mcIgm);
            if (igm && *(igm + g_off.igmPaused) == 0 && directinput::PollLeftStickClamped(sx, sy)) {
                g_updTarget = self;
                g_updX = sx;
                g_updY = sy;
                void* ret = g_origMonoInvoke(method, obj, params, exc);
                g_updTarget = nullptr;
                auto* pad = reinterpret_cast<float*>(self + g_off.mcPad);
                pad[0] = sx;
                pad[1] = sy;
                return ret;
            }
        }
    }
    return g_origMonoInvoke(method, obj, params, exc);
}

// Reflects `MyControllerScript`, `MyInputManager`, and `InGameMenuScript` metadata from `Assembly-CSharp`.
bool ResolveMono(const unity::MonoApi& mono, void*, void* const* images) {
    void* img = images[0];
    void* mc  = mono.classFromName(img, "", "MyControllerScript");
    void* im  = mono.classFromName(img, "", "MyInputManager");
    void* ig  = mono.classFromName(img, "", "InGameMenuScript");
    g_mcUpdate = mc ? mono.classGetMethod(mc, "Update", 0) : nullptr;
    g_mcFixed  = mc ? mono.classGetMethod(mc, "FixedUpdate", 0) : nullptr;
    return g_mcUpdate && g_mcFixed &&
           mono.FieldOffset(mc, "padInput",        g_off.mcPad)     &&
           mono.FieldOffset(mc, "inputmanager",    g_off.mcIm)      &&
           mono.FieldOffset(mc, "igm",             g_off.mcIgm)     &&
           mono.FieldOffset(im, "enablecontroller",g_off.imEnable)  &&
           mono.FieldOffset(ig, "isPaused",        g_off.igmPaused) &&
           mono.FieldOffset(ig, "controllerfocus", g_off.igmFocus);
}

} // namespace

// Installs the immediate `UnityPlayer.dll` icall hook during DllMain and spawns the deferred Mono worker.
bool Install() {
    // Verify we are loaded inside `Dusk.exe`.
    if (!hook::IsHostExecutable(L"Dusk.exe")) return false;

    // Hook `scripting_add_internal_call` synchronously before Unity registers its Input icalls.
    if (!unity::InstallIcallHook(&FilterIcall)) return false;

    // Spawn the deferred Mono reflection worker to swap `mono_runtime_invoke` once `Assembly-CSharp` loads.
    unity::MonoHookSpec spec{};
    spec.assemblies[0] = "Assembly-CSharp";
    spec.assemblyCount = 1;
    spec.onResolve     = &ResolveMono;
    spec.detour        = &HookMonoInvoke;
    spec.outOrigInvoke = &g_origMonoInvoke;
    return unity::InstallMonoInvokeHook(spec);
}

} // namespace mod::game
