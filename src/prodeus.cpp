// Prodeus (`Prodeus.exe`, Unity 2020.3.27f1 IL2CPP + Rewired) MKB movement-stick hook.
// Swaps UnityPlayer.dll's `il2cpp_runtime_invoke` global slot to intercept `InputManager::Update`:
// detaches Rewired joysticks from `_rwPlayer` (keeping HUD/glyphs/camera in KBM mode), injects
// clamped DirectInput left-stick `(x, y)` into `InputManager.moveDir` (gameplay + 3D automap),
// and drives `_moveHorizontal`/`_moveVertical` axis pulses on the campaign overworld map.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"
#include "headers/unity.h"

#include <cstdint>

namespace mod::game {
namespace {

constexpr int32_t kRewiredControllerTypeJoystick = 2;     // `Rewired.ControllerType.Joystick`
constexpr float   kOverworldPressThreshold       = 0.50f; // Stick deflection to trigger an overworld step
constexpr float   kOverworldReleaseThreshold     = 0.25f; // Hysteresis release threshold for overworld steps

unity::RuntimeApi g_il2cpp{};             // Loaded IL2CPP C API table
unity::InvokeFn   g_origInvoke = nullptr; // Original `il2cpp_runtime_invoke`

// Reflected IL2CPP `MethodInfo*` and static `FieldInfo*` handles.
void* g_imUpdate       = nullptr; // `InputManager::Update`
void* g_setExcludeAuto = nullptr; // `Rewired.Player+ControllerHelper::set_excludeFromControllerAutoAssignment`
void* g_getJoyCount    = nullptr; // `Rewired.Player+ControllerHelper::get_joystickCount`
void* g_clearCtrlType  = nullptr; // `Rewired.Player+ControllerHelper::ClearControllersOfType(ControllerType)`
void* g_gmmInstanceFld = nullptr; // `GameMenuManager::instance` static `FieldInfo*`
void* g_amdInstanceFld = nullptr; // `AutoMapDraw::instance` static `FieldInfo*`
void* g_giPausedFld    = nullptr; // `GameInfo::isPaused` static `FieldInfo*`
void* g_giMapModeFld   = nullptr; // `GameInfo::mapMode` static `FieldInfo*`
void* g_giOverworldFld = nullptr; // `GameInfo::isCampaignOverworld` static `FieldInfo*`

// Runtime-reflected IL2CPP instance field byte offsets.
struct {
    uint32_t imGameInputEnabled; // `InputManager.gameInputEnabled` (bool)
    uint32_t imMoveDir;          // `InputManager.moveDir` (Vector2: +0 = X right, +4 = Y forward)
    uint32_t imLastInputGamepad; // `InputManager.lastInputGamepad` (bool)
    uint32_t imMoveHorizontal;   // `InputManager._moveHorizontal` (`InputAxis`)
    uint32_t imMoveVertical;     // `InputManager._moveVertical` (`InputAxis`)
    uint32_t imRwPlayer;         // `InputManager._rwPlayer` (`Rewired.Player`)
    uint32_t axisActionPos;      // `InputAxis.actionPos` (`InputActionAxis`)
    uint32_t axisActionNeg;      // `InputAxis.actionNeg` (`InputActionAxis`)
    uint32_t actionPressed;      // `InputActionAxis.pressed` (int32: 0 = up, 1 = WasPressed, >=2 = held)
    uint32_t plControllers;      // `Rewired.Player.controllers` (`ControllerHelper`)
    uint32_t objCachedPtr;       // `UnityEngine.Object.m_CachedPtr` (native object liveness check)
    uint32_t gmmIsMainMenu;      // `GameMenuManager.isMainMenu` (bool)
    uint32_t amdMapOpen;         // `AutoMapDraw.mapOpen` (bool)
} g_off{};

void*    g_lastControllers = nullptr; // Last `ControllerHelper*` configured with auto-assign disabled
uint32_t g_detachTick      = 0;       // Frame counter throttling periodic Rewired joystick-detach checks
bool     g_owHeld[4]       = {};      // Per-direction hysteresis latches (+X, -X, +Y, -Y) for overworld map

// Checks whether a UnityEngine.Object pointer is non-null and backed by a live native object.
bool IsUnityObjectAlive(const uint8_t* obj) {
    return obj != nullptr && *reinterpret_cast<void* const*>(obj + g_off.objCachedPtr) != nullptr;
}

// Returns true when `GameMenuManager.instance` is alive and on the main menu scene.
bool IsMainMenuActive() {
    uint8_t* gmm = nullptr;
    g_il2cpp.il2cppFieldStaticGetValue(g_gmmInstanceFld, &gmm);
    return IsUnityObjectAlive(gmm) && *(gmm + g_off.gmmIsMainMenu) != 0;
}

// Returns true when `AutoMapDraw.instance` is alive and the 3D automap is open.
bool IsAutoMapOpen() {
    uint8_t* amd = nullptr;
    g_il2cpp.il2cppFieldStaticGetValue(g_amdInstanceFld, &amd);
    return IsUnityObjectAlive(amd) && *(amd + g_off.amdMapOpen) != 0;
}

// Detaches any Rewired joysticks from `_rwPlayer` so `lastInputGamepad` stays false (KBM HUD/camera).
void EnsureRewiredKbmOnly(uint8_t* inputMgr) {
    // Follow `InputManager._rwPlayer -> controllers (ControllerHelper)`.
    auto* player = *reinterpret_cast<uint8_t**>(inputMgr + g_off.imRwPlayer);
    if (!player) return;
    void* ctrl = *reinterpret_cast<void**>(player + g_off.plControllers);
    if (!ctrl) return;

    // Run every frame for the first 10 frames after Player creation, then throttle to once per 60 frames.
    const bool firstForCtrl = (ctrl != g_lastControllers);
    if (!firstForCtrl && ++g_detachTick >= 10u && (g_detachTick % 60u) != 0u) return;

    // Disable Rewired controller auto-assignment once per `ControllerHelper` instance.
    void* exc = nullptr;
    if (firstForCtrl) {
        g_lastControllers = ctrl;
        uint8_t excl = 1;
        void* args[1] = { &excl };
        g_origInvoke(g_setExcludeAuto, ctrl, args, &exc);
    }

    // Check if any joystick is currently attached to Player 0.
    exc = nullptr;
    void* boxedCount = g_origInvoke(g_getJoyCount, ctrl, nullptr, &exc);
    if (!boxedCount || exc) return;
    if (*reinterpret_cast<const int32_t*>(g_il2cpp.objectUnbox(boxedCount)) <= 0) return;

    // Detach all joysticks (`Rewired.ControllerType.Joystick == 2`).
    int32_t joyType = kRewiredControllerTypeJoystick;
    void* clearArgs[1] = { &joyType };
    exc = nullptr;
    g_origInvoke(g_clearCtrlType, ctrl, clearArgs, &exc);
}

// Updates one `InputActionAxis.pressed` counter with rising-edge hysteresis (`1` = `WasPressed`).
void PulseOverworldAxis(uint8_t* axis, uint32_t actionOff, float val, bool& held) {
    if (!axis) return;
    auto* action = *reinterpret_cast<uint8_t**>(axis + actionOff);
    if (!action) return;

    if (!held) {
        if (val > kOverworldPressThreshold) {
            held = true;
            *reinterpret_cast<int32_t*>(action + g_off.actionPressed) = 1;
        }
    } else if (val < kOverworldReleaseThreshold) {
        held = false;
    } else {
        *reinterpret_cast<int32_t*>(action + g_off.actionPressed) = 2;
    }
}

// Drives `CampPlayer`'s `MenuUp`/`MenuDown`/`MenuLeft`/`MenuRight` via `_moveHorizontal`/`_moveVertical`.
void InjectOverworldSteps(uint8_t* inputMgr, float sx, float sy) {
    auto* moveH = *reinterpret_cast<uint8_t**>(inputMgr + g_off.imMoveHorizontal);
    auto* moveV = *reinterpret_cast<uint8_t**>(inputMgr + g_off.imMoveVertical);
    PulseOverworldAxis(moveH, g_off.axisActionPos,  sx, g_owHeld[0]); // MenuRight (+X)
    PulseOverworldAxis(moveH, g_off.axisActionNeg, -sx, g_owHeld[1]); // MenuLeft  (-X)
    PulseOverworldAxis(moveV, g_off.axisActionPos,  sy, g_owHeld[2]); // MenuUp    (+Y)
    PulseOverworldAxis(moveV, g_off.axisActionNeg, -sy, g_owHeld[3]); // MenuDown  (-Y)
}

// Detour for UnityPlayer.dll's `il2cpp_runtime_invoke` global slot intercepting `InputManager::Update`.
void* __fastcall HookIl2CppInvoke(void* method, void* obj, void** params, void** exc) {
    // Pass through immediately for all IL2CPP methods other than `InputManager::Update`.
    if (method != g_imUpdate || !obj) {
        return g_origInvoke(method, obj, params, exc);
    }

    // Keep Rewired joysticks detached before `InputManager::Update` polls Rewired and updates HUD state.
    auto* self = static_cast<uint8_t*>(obj);
    EnsureRewiredKbmOnly(self);
    void* ret = g_origInvoke(method, obj, params, exc);

    // Read static `GameInfo` state flags and bail out in gamepad mode or on the main menu.
    uint8_t paused = 0, mapMode = 0, overworld = 0;
    g_il2cpp.il2cppFieldStaticGetValue(g_giPausedFld, &paused);
    g_il2cpp.il2cppFieldStaticGetValue(g_giMapModeFld, &mapMode);
    g_il2cpp.il2cppFieldStaticGetValue(g_giOverworldFld, &overworld);

    const bool inKbm = (*(self + g_off.imLastInputGamepad) == 0) && !IsMainMenuActive();
    float sx = 0.0f, sy = 0.0f;
    const bool hasStick = inKbm && directinput::PollLeftStickClamped(sx, sy);

    // Inject analog `moveDir` during active gameplay or while panning the 3D automap (`AutoMapDraw.mapOpen` / `mapMode`).
    const bool allowMoveDir =
        inKbm && (mapMode != 0 || IsAutoMapOpen() || (paused == 0 && *(self + g_off.imGameInputEnabled) != 0));
    if (allowMoveDir && hasStick) {
        auto* moveDir = reinterpret_cast<float*>(self + g_off.imMoveDir);
        moveDir[0] = sx;
        moveDir[1] = sy;
    }

    // Pulse overworld directional actions on the Mario-style campaign map; clear latches otherwise.
    if (inKbm && overworld != 0 && paused == 0 && hasStick) {
        InjectOverworldSteps(self, sx, sy);
    } else {
        g_owHeld[0] = g_owHeld[1] = g_owHeld[2] = g_owHeld[3] = false;
    }
    return ret;
}

// Reflects `InputManager`, `InputAxis`, `InputActionAxis`, `GameInfo`, `GameMenuManager`, and Rewired metadata.
bool ResolveIl2Cpp(const unity::RuntimeApi& api, void*, void* const* images) {
    // Require the optional static-field and unboxing IL2CPP APIs used by this mod.
    if (!api.il2cppFieldStaticGetValue || !api.objectUnbox) return false;
    g_il2cpp = api;

    // Look up classes from `Assembly-CSharp` (`images[0]`) and `Rewired_Core` (`images[1]`).
    void* gameImg    = images[0];
    void* rewiredImg = images[1];
    void* imCls      = api.classFromName(gameImg, "", "InputManager");
    void* axisCls    = api.classFromName(gameImg, "", "InputAxis");
    void* actAxisCls = api.classFromName(gameImg, "", "InputActionAxis");
    void* giCls      = api.classFromName(gameImg, "", "GameInfo");
    void* gmmCls     = api.classFromName(gameImg, "", "GameMenuManager");
    void* amdCls     = api.classFromName(gameImg, "", "AutoMapDraw");
    void* plCls      = api.classFromName(rewiredImg, "Rewired", "Player");
    void* ctrlCls    = api.FindNestedClass(plCls, "ControllerHelper");

    // Resolve target methods and static field handles.
    g_imUpdate       = imCls   ? api.classGetMethod(imCls, "Update", 0) : nullptr;
    g_setExcludeAuto = ctrlCls ? api.classGetMethod(ctrlCls, "set_excludeFromControllerAutoAssignment", 1) : nullptr;
    g_getJoyCount    = ctrlCls ? api.classGetMethod(ctrlCls, "get_joystickCount", 0) : nullptr;
    g_clearCtrlType  = ctrlCls ? api.classGetMethod(ctrlCls, "ClearControllersOfType", 1) : nullptr;
    g_gmmInstanceFld = gmmCls  ? api.classGetField(gmmCls, "instance") : nullptr;
    g_amdInstanceFld = amdCls  ? api.classGetField(amdCls, "instance") : nullptr;
    g_giPausedFld    = giCls   ? api.classGetField(giCls, "isPaused") : nullptr;
    g_giMapModeFld   = giCls   ? api.classGetField(giCls, "mapMode") : nullptr;
    g_giOverworldFld = giCls   ? api.classGetField(giCls, "isCampaignOverworld") : nullptr;

    // Resolve all required instance field offsets and fail if any metadata lookup is missing.
    return g_imUpdate && g_setExcludeAuto && g_getJoyCount && g_clearCtrlType &&
           g_gmmInstanceFld && g_amdInstanceFld && g_giPausedFld && g_giMapModeFld && g_giOverworldFld &&
           api.FieldOffset(imCls,      "gameInputEnabled", g_off.imGameInputEnabled) &&
           api.FieldOffset(imCls,      "moveDir",          g_off.imMoveDir)          &&
           api.FieldOffset(imCls,      "lastInputGamepad", g_off.imLastInputGamepad) &&
           api.FieldOffset(imCls,      "_moveHorizontal",  g_off.imMoveHorizontal)   &&
           api.FieldOffset(imCls,      "_moveVertical",    g_off.imMoveVertical)     &&
           api.FieldOffset(imCls,      "_rwPlayer",        g_off.imRwPlayer)         &&
           api.FieldOffset(axisCls,    "actionPos",        g_off.axisActionPos)      &&
           api.FieldOffset(axisCls,    "actionNeg",        g_off.axisActionNeg)      &&
           api.FieldOffset(actAxisCls, "pressed",          g_off.actionPressed)      &&
           api.FieldOffset(plCls,      "controllers",      g_off.plControllers)      &&
           api.FieldOffset(gmmCls,     "m_CachedPtr",      g_off.objCachedPtr)       &&
           api.FieldOffset(gmmCls,     "isMainMenu",       g_off.gmmIsMainMenu)      &&
           api.FieldOffset(amdCls,     "mapOpen",          g_off.amdMapOpen);
}

} // namespace

// Verifies `Prodeus.exe` and starts the deferred `mod::unity` IL2CPP invoke hook worker.
bool Install() {
    if (!hook::IsHostExecutable(L"Prodeus.exe")) return false;

    unity::HookSpec spec{};
    spec.runtime       = unity::Runtime::Il2Cpp;
    spec.assemblies[0] = "Assembly-CSharp";
    spec.assemblies[1] = "Rewired_Core";
    spec.assemblyCount = 2;
    spec.onResolve     = &ResolveIl2Cpp;
    spec.detour        = &HookIl2CppInvoke;
    spec.outOrigInvoke = &g_origInvoke;
    return unity::InstallInvokeHook(spec);
}

} // namespace mod::game
