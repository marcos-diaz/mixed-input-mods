// Enter the Gungeon (`EtG.exe`, Unity 2017.4.27 Mono + InControl) MKB movement-stick hook.
// Swaps UnityPlayer.dll's `mono_runtime_invoke` global slot to intercept `InControlManager::{Update,FixedUpdate}`:
// clears InControl device managers and detaches controllers (keeping HUD/glyphs/aim in KBM mode) and injects
// clamped DirectInput left-stick `(x, y)` into `GungeonActions.Move` while gating on active gameplay states.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"
#include "headers/unity.h"

#include <cstdint>

namespace mod::game {
namespace {

constexpr int32_t kBindingDevice        = 1; // `InControl.BindingSourceType.DeviceBindingSource`
constexpr int32_t kBindingKey           = 2; // `InControl.BindingSourceType.KeyBindingSource`
constexpr int32_t kBindingUnknownDevice = 4; // `InControl.BindingSourceType.UnknownDeviceBindingSource`

constexpr int32_t kInputAllInput        = 0; // `PlayerInputState.AllInput`
constexpr int32_t kInputOnlyMovement    = 2; // `PlayerInputState.OnlyMovement`
constexpr int32_t kInputFoyerInputOnly  = 3; // `PlayerInputState.FoyerInputOnly`

unity::MonoApi      g_mono{};                   // Loaded Mono C API table (`mono.dll`)
unity::MonoInvokeFn g_origMonoInvoke = nullptr; // Original `mono_runtime_invoke`

// Reflected managed methods, vtables, and static field handles.
void* g_icUpdate          = nullptr; // `InControl.InControlManager::Update`
void* g_icFixedUpdate     = nullptr; // `InControl.InControlManager::FixedUpdate`
void* g_imDetachDevice    = nullptr; // `InControl.InputManager::DetachDevice(InputDevice)`
void* g_pcGetInputState   = nullptr; // `PlayerController::get_CurrentInputState`
void* g_imVtable          = nullptr; // `InControl.InputManager` MonoVTable*
void* g_imDevMgrsFld      = nullptr; // `InControl.InputManager::deviceManagers` static MonoClassField*
void* g_imDevicesFld      = nullptr; // `InControl.InputManager::devices` static MonoClassField*
void* g_gmVtable          = nullptr; // `GameManager` MonoVTable*
void* g_gmInstanceFld     = nullptr; // `GameManager::mr_manager` static MonoClassField*
void* g_gmBossIntroFld    = nullptr; // `GameManager::IsBossIntro` static MonoClassField*

// Runtime-reflected managed instance field byte offsets.
struct {
    uint32_t objCachedPtr;     // `UnityEngine.Object.m_CachedPtr` (native object liveness check)
    uint32_t gmPaused;         // `GameManager.m_paused` (bool)
    uint32_t gmLoading;        // `GameManager.m_loadingLevel` (bool)
    uint32_t gmSelectingChar;  // `GameManager.IsSelectingCharacter` (bool)
    uint32_t gmPlayer;         // `GameManager.m_player` (`PlayerController`)
    uint32_t pcIsTalking;      // `PlayerController.IsTalking` (bool)
    uint32_t pcActiveActions;  // `PlayerController.m_activeActions` (`GungeonActions`)
    uint32_t gaMove;           // `GungeonActions.Move` (`PlayerTwoAxisAction`)
    uint32_t pasLastInputType; // `InControl.PlayerActionSet.LastInputType` (int32)
    uint32_t axisThisValue;    // `InControl.TwoAxisInputControl.thisValue` (Vector2)
    uint32_t axisX;            // `InControl.TwoAxisInputControl.<X>k__BackingField` (float)
    uint32_t axisY;            // `InControl.TwoAxisInputControl.<Y>k__BackingField` (float)
    uint32_t axisThisState;    // `InControl.TwoAxisInputControl.thisState` (bool)
} g_off{};

unity::ManagedList g_devMgrList{}; // Cached `List<InputDeviceManager>` layout
unity::ManagedList g_devList{};    // Cached `List<InputDevice>` layout
uint32_t           g_detachTick = 0; // Frame counter throttling periodic InControl device checks

// Clears InControl's device managers and detaches any active controllers so HUD/aim stay KBM-only.
void EnsureInControlKbmOnly() {
    // Run every frame for the first 10 frames after startup, then throttle to once per 60 frames.
    if (++g_detachTick >= 10u && (g_detachTick % 60u) != 0u) return;

    // Clear `InControl.InputManager.deviceManagers` so no Native/XInput/Unity joystick manager polls devices.
    void* devMgrs = nullptr;
    g_mono.GetStaticField(g_imVtable, g_imDevMgrsFld, &devMgrs);
    if (g_devMgrList.Reflect(g_mono, devMgrs)) {
        g_devMgrList.Clear(g_origMonoInvoke, devMgrs);
    }

    // Detach any already-attached `InControl.InputDevice` instances via `InputManager.DetachDevice`.
    void* devices = nullptr;
    g_mono.GetStaticField(g_imVtable, g_imDevicesFld, &devices);
    if (!g_devList.Reflect(g_mono, devices)) return;

    int32_t count = g_devList.Count(devices);
    if (count <= 0) return;
    if (count > 16) count = 16;

    // Snapshot device pointers before detaching because `DetachDevice` mutates `InputManager.devices`.
    void* toDetach[16] = {};
    int32_t n = 0;
    for (int32_t i = 0; i < count; ++i) {
        if (void* dev = g_devList.GetPtr(g_mono, devices, i)) toDetach[n++] = dev;
    }
    for (int32_t i = 0; i < n; ++i) {
        void* args[1] = { toDetach[i] };
        void* exc = nullptr;
        g_origMonoInvoke(g_imDetachDevice, nullptr, args, &exc);
    }
}

// Returns true only during active gameplay and outputs the primary player's `GungeonActions`.
bool CanInjectMovement(uint8_t*& outActions) {
    outActions = nullptr;

    // Read static `GameManager.mr_manager` and block during pause, loading, boss intro, or character select.
    uint8_t* gm = nullptr;
    g_mono.GetStaticField(g_gmVtable, g_gmInstanceFld, &gm);
    if (!unity::IsObjectAlive(gm, g_off.objCachedPtr)) return false;

    uint8_t bossIntro = 0;
    g_mono.GetStaticField(g_gmVtable, g_gmBossIntroFld, &bossIntro);
    if (bossIntro != 0 || *(gm + g_off.gmPaused) != 0 ||
        *(gm + g_off.gmLoading) != 0 || *(gm + g_off.gmSelectingChar) != 0) {
        return false;
    }

    // Verify `GameManager.m_player` is alive and not conversing with an NPC.
    auto* player = *reinterpret_cast<uint8_t**>(gm + g_off.gmPlayer);
    if (!unity::IsObjectAlive(player, g_off.objCachedPtr) || *(player + g_off.pcIsTalking) != 0) return false;

    // Require a movement-permitting `PlayerInputState` (`AllInput`, `OnlyMovement`, or `FoyerInputOnly`).
    void* exc = nullptr;
    void* boxedState = g_origMonoInvoke(g_pcGetInputState, player, nullptr, &exc);
    if (!boxedState || exc) return false;
    const int32_t state = *reinterpret_cast<const int32_t*>(g_mono.objectUnbox(boxedState));
    if (state != kInputAllInput && state != kInputOnlyMovement && state != kInputFoyerInputOnly) {
        return false;
    }

    // Resolve `PlayerController.m_activeActions` (`GungeonActions`) and keep `LastInputType` on KBM.
    auto* actions = *reinterpret_cast<uint8_t**>(player + g_off.pcActiveActions);
    if (!actions) return false;

    auto* lastType = reinterpret_cast<int32_t*>(actions + g_off.pasLastInputType);
    if (*lastType == kBindingDevice || *lastType == kBindingUnknownDevice) {
        *lastType = kBindingKey;
    }

    outActions = actions;
    return true;
}

// Detour for UnityPlayer.dll's `mono_runtime_invoke` slot intercepting `InControlManager::{Update,FixedUpdate}`.
void* __fastcall HookMonoInvoke(void* method, void* obj, void** params, void** exc) {
    // Pass through immediately for all Mono methods other than `InControlManager::{Update,FixedUpdate}`.
    if ((method != g_icUpdate && method != g_icFixedUpdate) || !obj) {
        return g_origMonoInvoke(method, obj, params, exc);
    }

    // Strip InControl gamepad managers/devices before `InputManager.UpdateInternal()` polls them.
    EnsureInControlKbmOnly();
    void* ret = g_origMonoInvoke(method, obj, params, exc);

    // After InControl refreshes KBM bindings, inject clamped DirectInput left-stick `(sx, sy)` into `Move`.
    uint8_t* actions = nullptr;
    float sx = 0.0f, sy = 0.0f;
    if (CanInjectMovement(actions) && directinput::PollLeftStickClamped(sx, sy)) {
        if (auto* move = *reinterpret_cast<uint8_t**>(actions + g_off.gaMove)) {
            auto* val = reinterpret_cast<float*>(move + g_off.axisThisValue);
            val[0] = sx;
            val[1] = sy;
            *reinterpret_cast<float*>(move + g_off.axisX) = sx;
            *reinterpret_cast<float*>(move + g_off.axisY) = sy;
            *(move + g_off.axisThisState) = 1;
        }
    }
    return ret;
}

// Reflects `InControl`, `GungeonActions`, `GameManager`, and `PlayerController` metadata from `Assembly-CSharp`.
bool ResolveMono(const unity::MonoApi& mono, void* domain, void* const* images) {
    // Require the optional static-field, class, unboxing, and array Mono APIs used by this mod.
    if (!mono.classVtable || !mono.fieldStaticGetValue || !mono.objectGetClass ||
        !mono.objectUnbox || !mono.arrayAddrWithSize) {
        return false;
    }
    g_mono = mono;

    // Look up target classes from `Assembly-CSharp` (`images[0]`).
    void* img     = images[0];
    void* icCls   = mono.classFromName(img, "InControl", "InControlManager");
    void* imCls   = mono.classFromName(img, "InControl", "InputManager");
    void* pasCls  = mono.classFromName(img, "InControl", "PlayerActionSet");
    void* axisCls = mono.classFromName(img, "InControl", "TwoAxisInputControl");
    void* gaCls   = mono.classFromName(img, "", "GungeonActions");
    void* gmCls   = mono.classFromName(img, "", "GameManager");
    void* pcCls   = mono.classFromName(img, "", "PlayerController");

    // Resolve managed methods, vtables, and static field handles.
    g_icUpdate        = icCls ? mono.classGetMethod(icCls, "Update", 0) : nullptr;
    g_icFixedUpdate   = icCls ? mono.classGetMethod(icCls, "FixedUpdate", 0) : nullptr;
    g_imDetachDevice  = imCls ? mono.classGetMethod(imCls, "DetachDevice", 1) : nullptr;
    g_pcGetInputState = pcCls ? mono.classGetMethod(pcCls, "get_CurrentInputState", 0) : nullptr;
    g_imVtable        = imCls ? mono.classVtable(domain, imCls) : nullptr;
    g_imDevMgrsFld    = imCls ? mono.classGetField(imCls, "deviceManagers") : nullptr;
    g_imDevicesFld    = imCls ? mono.classGetField(imCls, "devices") : nullptr;
    g_gmVtable        = gmCls ? mono.classVtable(domain, gmCls) : nullptr;
    g_gmInstanceFld   = gmCls ? mono.classGetField(gmCls, "mr_manager") : nullptr;
    g_gmBossIntroFld  = gmCls ? mono.classGetField(gmCls, "IsBossIntro") : nullptr;

    // Resolve all required instance field offsets and fail if any metadata lookup is missing.
    return g_icUpdate && g_icFixedUpdate && g_imDetachDevice && g_pcGetInputState &&
           g_imVtable && g_imDevMgrsFld && g_imDevicesFld &&
           g_gmVtable && g_gmInstanceFld && g_gmBossIntroFld &&
           mono.FieldOffset(gmCls,   "m_CachedPtr",           g_off.objCachedPtr)     &&
           mono.FieldOffset(gmCls,   "m_paused",              g_off.gmPaused)         &&
           mono.FieldOffset(gmCls,   "m_loadingLevel",        g_off.gmLoading)        &&
           mono.FieldOffset(gmCls,   "IsSelectingCharacter",  g_off.gmSelectingChar)  &&
           mono.FieldOffset(gmCls,   "m_player",              g_off.gmPlayer)         &&
           mono.FieldOffset(pcCls,   "IsTalking",             g_off.pcIsTalking)      &&
           mono.FieldOffset(pcCls,   "m_activeActions",       g_off.pcActiveActions)  &&
           mono.FieldOffset(gaCls,   "Move",                  g_off.gaMove)           &&
           mono.FieldOffset(pasCls,  "LastInputType",         g_off.pasLastInputType) &&
           mono.FieldOffset(axisCls, "thisValue",             g_off.axisThisValue)    &&
           mono.FieldOffset(axisCls, "<X>k__BackingField",    g_off.axisX)            &&
           mono.FieldOffset(axisCls, "<Y>k__BackingField",    g_off.axisY)            &&
           mono.FieldOffset(axisCls, "thisState",             g_off.axisThisState);
}

} // namespace

// Verifies `EtG.exe` and starts the deferred `mod::unity` Mono invoke hook worker.
bool Install() {
    if (!hook::IsHostExecutable(L"EtG.exe")) return false;

    unity::MonoHookSpec spec{};
    spec.assemblies[0] = "Assembly-CSharp";
    spec.assemblyCount = 1;
    spec.onResolve     = &ResolveMono;
    spec.detour        = &HookMonoInvoke;
    spec.outOrigInvoke = &g_origMonoInvoke;
    return unity::InstallMonoInvokeHook(spec);
}

} // namespace mod::game
