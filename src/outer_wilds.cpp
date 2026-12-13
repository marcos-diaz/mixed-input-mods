// Outer Wilds (`OuterWilds.exe`, Unity 2019.4.39f1 Mono + Unity.InputSystem) MKB movement-stick hook.
// Swaps UnityPlayer.dll's `mono_runtime_invoke` global slot to intercept `OWInput::Update`:
// disables enabled Unity InputSystem Gamepad devices (keeping HUD/prompts/camera in KBM mode) and
// injects clamped DirectInput left-stick `(x, y)` into `moveXZ`, `thrustX`, and `thrustZ` commands.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"
#include "headers/unity.h"

#include <cstdint>

namespace mod::game {
namespace {

constexpr int32_t kInputTypeGamePad  = 1; // `InputConsts.InputType.GamePad`
constexpr int32_t kInputTypeKeyboard = 4; // `InputConsts.InputType.Keyboard`
constexpr int32_t kPauseFlagReading  = 2; // `OWTime.PauseType.Reading` (unfreezes on movement)
constexpr int32_t kNumPauseTypes     = 7; // `OWTime.kNumPauseTypes`

// `InputMode` bitmask permitting analog movement injection (excludes Menu, Dialogue, Roasting, Rebinding, None).
constexpr int32_t kAllowedInputModes =
    1    | // InputMode.Character (walking, air control, jetpack, zero-G)
    8    | // InputMode.ShipComputer (Ship Log rumor panning)
    16   | // InputMode.Map (Solar System map panning)
    128  | // InputMode.ShipCockpit (ship flight)
    256  | // InputMode.LandingCam (ship landing camera)
    512  | // InputMode.ModelShip (model ship flight)
    4096;  // InputMode.NomaiRemoteCam (character movement while viewing projection stone)

unity::MonoApi      g_mono{};                   // Loaded Mono C API table
unity::MonoInvokeFn g_origMonoInvoke = nullptr; // Original `mono_runtime_invoke`

// Reflected managed classes, methods, vtables, and static field handles.
void* g_imCls           = nullptr; // `InputManager` MonoClass* (for safe runtime type check)
void* g_owInputUpdate   = nullptr; // `OWInput::Update`
void* g_getMoveXZ       = nullptr; // `InputLibrary::get_moveXZ` (character movement & map/log pan)
void* g_getThrustX      = nullptr; // `InputLibrary::get_thrustX` (jetpack, ship, & model ship X thrust)
void* g_getThrustZ      = nullptr; // `InputLibrary::get_thrustZ` (jetpack, ship, & model ship Z thrust)
void* g_enableAllActs   = nullptr; // `InputCommandManager::EnableAllInputCommandActions(bool)`
void* g_devGetEnabled   = nullptr; // `UnityEngine.InputSystem.InputDevice::get_enabled`
void* g_isDisableDevice = nullptr; // `UnityEngine.InputSystem.InputSystem::DisableDevice(InputDevice, bool)`
void* g_owInputVtable   = nullptr; // `OWInput` MonoVTable*
void* g_owIsReadyFld    = nullptr; // `OWInput::isReady` static MonoClassField*
void* g_owMgrFld        = nullptr; // `OWInput::inputManagerInstance` static MonoClassField*
void* g_cmdMgrVtable    = nullptr; // `InputCommandManager` MonoVTable*
void* g_mappedActsFld   = nullptr; // `InputCommandManager::MappedInputActions` static MonoClassField*
void* g_baseMgrVtable   = nullptr; // `BaseInputManager` MonoVTable*
void* g_curModeFld      = nullptr; // `BaseInputManager::_currentInputMode` static MonoClassField*
void* g_owTimeVtable    = nullptr; // `OWTime` MonoVTable*
void* g_pauseFlagsFld   = nullptr; // `OWTime::s_pauseFlags` static MonoClassField*
void* g_gpVtable        = nullptr; // `UnityEngine.InputSystem.Gamepad` MonoVTable*
void* g_gpCountFld      = nullptr; // `UnityEngine.InputSystem.Gamepad::s_GamepadCount` static MonoClassField*
void* g_gpArrayFld      = nullptr; // `UnityEngine.InputSystem.Gamepad::s_Gamepads` static MonoClassField*

// Runtime-reflected managed field byte offsets.
struct {
    uint32_t imCmdMgr;      // `InputManager.commandManager` (`InputCommandManager`)
    uint32_t imLastCmdType; // `InputManager.LastCommandInputType` (int32)
    uint32_t cmdAxisValue;  // `AbstractCommands.<AxisValue>k__BackingField` (Vector2)
    uint32_t cmdAxisAccum;  // `AbstractCommands.<AxisValueAccumulated>k__BackingField` (Vector2)
    uint32_t cmdIsActive;   // `AbstractCommands.<IsActiveThisFrame>k__BackingField` (bool)
} g_off{};

uint32_t g_disableTick = 0; // Frame counter throttling periodic Unity InputSystem gamepad checks

// Disables any enabled `UnityEngine.InputSystem.Gamepad` devices so HUD/prompts and controls stay KBM-only.
void EnsureInputSystemKbmOnly() {
    // Wait until `OWInput` and `InputCommandManager.MappedInputActions` have finished initializing.
    uint8_t ready = 0;
    g_mono.fieldStaticGetValue(g_owInputVtable, g_owIsReadyFld, &ready);
    if (ready == 0) return;

    void* mappedActs = nullptr;
    g_mono.fieldStaticGetValue(g_cmdMgrVtable, g_mappedActsFld, &mappedActs);
    if (!mappedActs) return;

    // Run every frame for the first 10 ready frames, then throttle to once per 60 frames.
    if (++g_disableTick >= 10u && (g_disableTick % 60u) != 0u) return;

    // Resolve `OWInput.inputManagerInstance` (`InputManager`) and its `commandManager`.
    uint8_t* mgr = nullptr;
    g_mono.fieldStaticGetValue(g_owInputVtable, g_owMgrFld, &mgr);
    if (!mgr || g_mono.objectGetClass(mgr) != g_imCls) return;

    // Collect any currently enabled `UnityEngine.InputSystem.Gamepad` devices.
    void* toDisable[16] = {};
    int32_t disableCount = 0;
    int32_t count = 0;
    void* arr = nullptr;
    g_mono.fieldStaticGetValue(g_gpVtable, g_gpCountFld, &count);
    g_mono.fieldStaticGetValue(g_gpVtable, g_gpArrayFld, &arr);
    if (arr && count > 0) {
        if (count > 16) count = 16;
        for (int32_t i = 0; i < count; ++i) {
            void* gp = *reinterpret_cast<void**>(
                g_mono.arrayAddrWithSize(arr, sizeof(void*), static_cast<uintptr_t>(i)));
            if (!gp) continue;

            void* exc = nullptr;
            void* boxedEn = g_origMonoInvoke(g_devGetEnabled, gp, nullptr, &exc);
            if (!boxedEn || exc) continue;
            if (*reinterpret_cast<const uint8_t*>(g_mono.objectUnbox(boxedEn)) != 0) {
                toDisable[disableCount++] = gp;
            }
        }
    }

    // Mirror `InputManager.ChangeControllersEnabled`: toggle all actions off/on around `DisableDevice`
    // so Unity 2019.4's InputSystem doesn't desync keyboard/mouse action bindings on device change.
    if (disableCount > 0) {
        void* cmdMgr = *reinterpret_cast<void**>(mgr + g_off.imCmdMgr);
        if (cmdMgr) {
            uint8_t off = 0;
            void* offArgs[1] = { &off };
            void* exc = nullptr;
            g_origMonoInvoke(g_enableAllActs, cmdMgr, offArgs, &exc);

            for (int32_t i = 0; i < disableCount; ++i) {
                uint8_t keepSending = 0;
                void* args[2] = { toDisable[i], &keepSending };
                exc = nullptr;
                g_origMonoInvoke(g_isDisableDevice, nullptr, args, &exc);
            }

            uint8_t on = 1;
            void* onArgs[1] = { &on };
            exc = nullptr;
            g_origMonoInvoke(g_enableAllActs, cmdMgr, onArgs, &exc);
        }
    }

    // If `InputManager.LastCommandInputType` ever latched to `GamePad`, restore `Keyboard` for KBM glyphs.
    auto* lastType = reinterpret_cast<int32_t*>(mgr + g_off.imLastCmdType);
    if ((*lastType & kInputTypeGamePad) != 0) {
        *lastType = kInputTypeKeyboard;
    }
}

// Returns true when `OWInput` is ready, the active `InputMode` permits movement, and no non-Reading pause is active.
bool CanInjectMovement() {
    // Require `OWInput.isReady` so `InputCommandManager.MappedInputActions` is initialized.
    uint8_t ready = 0;
    g_mono.fieldStaticGetValue(g_owInputVtable, g_owIsReadyFld, &ready);
    if (ready == 0) return false;

    // Gate on `BaseInputManager._currentInputMode` to exclude menus, dialogue, roasting, rebinding, and locked states.
    int32_t mode = 0;
    g_mono.fieldStaticGetValue(g_baseMgrVtable, g_curModeFld, &mode);
    if (mode == 0 || (mode & kAllowedInputModes) == 0) return false;

    // Block whenever any `OWTime.s_pauseFlags` entry other than `PauseType.Reading` is set.
    void* flagsArr = nullptr;
    g_mono.fieldStaticGetValue(g_owTimeVtable, g_pauseFlagsFld, &flagsArr);
    if (flagsArr) {
        for (int32_t i = 0; i < kNumPauseTypes; ++i) {
            if (i == kPauseFlagReading) continue;
            const uint8_t flag = *g_mono.arrayAddrWithSize(flagsArr, 1, static_cast<uintptr_t>(i));
            if (flag != 0) return false;
        }
    }
    return true;
}

// Writes `(x, y)` into an `AbstractCommands` instance's current and accumulated axis values.
void WriteCommandAxis(void* getterMethod, float x, float y, bool active) {
    void* exc = nullptr;
    auto* cmd = static_cast<uint8_t*>(g_origMonoInvoke(getterMethod, nullptr, nullptr, &exc));
    if (!cmd || exc) return;

    auto* val   = reinterpret_cast<float*>(cmd + g_off.cmdAxisValue);
    auto* accum = reinterpret_cast<float*>(cmd + g_off.cmdAxisAccum);
    val[0]   = x;
    val[1]   = y;
    accum[0] = x;
    accum[1] = y;
    *(cmd + g_off.cmdIsActive) = active ? 1 : 0;
}

// Detour for UnityPlayer.dll's `mono_runtime_invoke` global slot intercepting `OWInput::Update`.
void* __fastcall HookMonoInvoke(void* method, void* obj, void** params, void** exc) {
    // Pass through immediately for all Mono methods other than `OWInput::Update`.
    if (method != g_owInputUpdate || !obj) {
        return g_origMonoInvoke(method, obj, params, exc);
    }

    // Disable Unity InputSystem gamepads before `InputSystem.Update()` and `InputCommandManager.Update()` run.
    EnsureInputSystemKbmOnly();
    void* ret = g_origMonoInvoke(method, obj, params, exc);

    // After `OWInput::Update` refreshes KBM commands, overwrite character & ship movement axes if stick is deflected.
    float sx = 0.0f, sy = 0.0f;
    if (CanInjectMovement() && directinput::PollLeftStickClamped(sx, sy)) {
        WriteCommandAxis(g_getMoveXZ,  sx, sy,   true);
        WriteCommandAxis(g_getThrustX, sx, 0.0f, sx != 0.0f);
        WriteCommandAxis(g_getThrustZ, sy, 0.0f, sy != 0.0f);
    }
    return ret;
}

// Reflects `OWInput`, `BaseInputManager`, `InputManager`, `OWTime`, `InputLibrary`, `AbstractCommands`, and InputSystem.
bool ResolveMono(const unity::MonoApi& mono, void* domain, void* const* images) {
    // Require the optional static-field, class, unboxing, and array Mono APIs used by this mod.
    if (!mono.classVtable || !mono.fieldStaticGetValue || !mono.objectGetClass ||
        !mono.objectUnbox || !mono.arrayAddrWithSize) {
        return false;
    }
    g_mono = mono;

    // Look up classes from `Assembly-CSharp` (`images[0]`) and `Unity.InputSystem` (`images[1]`).
    void* gameImg   = images[0];
    void* isImg     = images[1];
    void* owCls     = mono.classFromName(gameImg, "", "OWInput");
    void* baseCls   = mono.classFromName(gameImg, "", "BaseInputManager");
    void* imCls     = mono.classFromName(gameImg, "", "InputManager");
    void* cmdMgrCls = mono.classFromName(gameImg, "", "InputCommandManager");
    void* timeCls   = mono.classFromName(gameImg, "", "OWTime");
    void* libCls    = mono.classFromName(gameImg, "", "InputLibrary");
    void* cmdCls    = mono.classFromName(gameImg, "", "AbstractCommands");
    void* gpCls     = mono.classFromName(isImg, "UnityEngine.InputSystem", "Gamepad");
    void* devCls    = mono.classFromName(isImg, "UnityEngine.InputSystem", "InputDevice");
    void* isCls     = mono.classFromName(isImg, "UnityEngine.InputSystem", "InputSystem");

    // Resolve managed methods, vtables, and static field handles.
    g_imCls           = imCls;
    g_owInputUpdate   = owCls     ? mono.classGetMethod(owCls, "Update", 0) : nullptr;
    g_getMoveXZ       = libCls    ? mono.classGetMethod(libCls, "get_moveXZ", 0) : nullptr;
    g_getThrustX      = libCls    ? mono.classGetMethod(libCls, "get_thrustX", 0) : nullptr;
    g_getThrustZ      = libCls    ? mono.classGetMethod(libCls, "get_thrustZ", 0) : nullptr;
    g_enableAllActs   = cmdMgrCls ? mono.classGetMethod(cmdMgrCls, "EnableAllInputCommandActions", 1) : nullptr;
    g_devGetEnabled   = devCls    ? mono.classGetMethod(devCls, "get_enabled", 0) : nullptr;
    g_isDisableDevice = isCls     ? mono.classGetMethod(isCls, "DisableDevice", 2) : nullptr;
    g_owInputVtable   = owCls     ? mono.classVtable(domain, owCls) : nullptr;
    g_owIsReadyFld    = owCls     ? mono.classGetField(owCls, "isReady") : nullptr;
    g_owMgrFld        = owCls     ? mono.classGetField(owCls, "inputManagerInstance") : nullptr;
    g_cmdMgrVtable    = cmdMgrCls ? mono.classVtable(domain, cmdMgrCls) : nullptr;
    g_mappedActsFld   = cmdMgrCls ? mono.classGetField(cmdMgrCls, "MappedInputActions") : nullptr;
    g_baseMgrVtable   = baseCls   ? mono.classVtable(domain, baseCls) : nullptr;
    g_curModeFld      = baseCls   ? mono.classGetField(baseCls, "_currentInputMode") : nullptr;
    g_owTimeVtable    = timeCls   ? mono.classVtable(domain, timeCls) : nullptr;
    g_pauseFlagsFld   = timeCls   ? mono.classGetField(timeCls, "s_pauseFlags") : nullptr;
    g_gpVtable        = gpCls     ? mono.classVtable(domain, gpCls) : nullptr;
    g_gpCountFld      = gpCls     ? mono.classGetField(gpCls, "s_GamepadCount") : nullptr;
    g_gpArrayFld      = gpCls     ? mono.classGetField(gpCls, "s_Gamepads") : nullptr;

    // Resolve all required instance field offsets and fail if any metadata lookup is missing.
    return g_imCls && g_owInputUpdate && g_getMoveXZ && g_getThrustX && g_getThrustZ &&
           g_enableAllActs && g_devGetEnabled && g_isDisableDevice && g_owInputVtable &&
           g_owIsReadyFld && g_owMgrFld && g_cmdMgrVtable && g_mappedActsFld &&
           g_baseMgrVtable && g_curModeFld && g_owTimeVtable && g_pauseFlagsFld &&
           g_gpVtable && g_gpCountFld && g_gpArrayFld &&
           mono.FieldOffset(imCls,  "commandManager",                             g_off.imCmdMgr)      &&
           mono.FieldOffset(imCls,  "LastCommandInputType",                       g_off.imLastCmdType) &&
           mono.FieldOffset(cmdCls, "<AxisValue>k__BackingField",                 g_off.cmdAxisValue)  &&
           mono.FieldOffset(cmdCls, "<AxisValueAccumulated>k__BackingField",      g_off.cmdAxisAccum)  &&
           mono.FieldOffset(cmdCls, "<IsActiveThisFrame>k__BackingField",         g_off.cmdIsActive);
}

} // namespace

// Verifies `OuterWilds.exe` and starts the deferred `mod::unity` Mono invoke hook worker.
bool Install() {
    if (!hook::IsHostExecutable(L"OuterWilds.exe")) return false;

    unity::MonoHookSpec spec{};
    spec.assemblies[0] = "Assembly-CSharp";
    spec.assemblies[1] = "Unity.InputSystem";
    spec.assemblyCount = 2;
    spec.onResolve     = &ResolveMono;
    spec.detour        = &HookMonoInvoke;
    spec.outOrigInvoke = &g_origMonoInvoke;
    return unity::InstallMonoInvokeHook(spec);
}

} // namespace mod::game
