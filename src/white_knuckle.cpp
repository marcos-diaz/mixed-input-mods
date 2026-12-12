// White Knuckle (`White Knuckle.exe`, Unity 6000.3.9f1 Mono + Rewired) MKB movement-stick hook.
// Swaps UnityPlayer.dll's `mono_runtime_invoke` global slot to intercept `InputManager::Update`:
// detaches any Rewired joysticks from Player 0 (keeping HUD/glyphs/camera in KBM mode) and injects
// analog DirectInput left-stick `(x, y)` into the `"Move"` `InputManager.VectorInput` after
// `UpdateInputs()` while gating on active gameplay, pause, loading, cutscene, and input-lock flags.

#include "headers/game.h"
#include "headers/gamepad.h"
#include "headers/hook.h"
#include "headers/unity.h"

#include <cstdint>
#include <cstring>

namespace mod::game {
namespace {

unity::MonoApi      g_mono{};                   // Loaded Mono C API table
unity::MonoInvokeFn g_origMonoInvoke = nullptr; // Original `mono_runtime_invoke`

// Reflected managed methods, vtable, and static field handles.
void* g_imUpdate       = nullptr; // `InputManager::Update`
void* g_setExcludeAuto = nullptr; // `Rewired.Player+ControllerHelper::set_excludeFromControllerAutoAssignment`
void* g_getJoyCount    = nullptr; // `Rewired.Player+ControllerHelper::get_joystickCount`
void* g_clearCtrlType  = nullptr; // `Rewired.Player+ControllerHelper::ClearControllersOfType`
void* g_getKeyboard    = nullptr; // `Rewired.Player+ControllerHelper::get_Keyboard`
void* g_setLastActive  = nullptr; // `Rewired.Player+ControllerHelper::SetLastActiveController`
void* g_gmVtable       = nullptr; // `CL_GameManager` MonoVTable* (for reading static `gMan`)
void* g_gmInstanceFld  = nullptr; // `CL_GameManager::gMan` MonoClassField*

// Runtime-reflected managed field byte offsets.
struct {
    uint32_t imPlayer, imVecInputs;
    uint32_t viName, viVector;
    uint32_t plControllers, objCachedPtr;
    uint32_t gmLocalPlayer, gmPaused, gmLoading, gmLockPlayer, gmLockInput;
    uint32_t entPaused, entMoveLocked, entCutscene;
    uint32_t listItems, listSize;
} g_off{};

void*    g_lastControllers = nullptr; // Last `ControllerHelper*` configured with auto-assign disabled
uint32_t g_detachTick      = 0;       // Frame counter throttling periodic Rewired joystick-detach checks

// Detaches any Rewired joysticks from Player 0 so `InputManager.IsGamepad()` stays false (KBM HUD/camera).
void EnsureRewiredKbmOnly(uint8_t* inputMgr) {
    // Follow `InputManager.player -> controllers (ControllerHelper)`.
    auto* player = *reinterpret_cast<uint8_t**>(inputMgr + g_off.imPlayer);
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
        g_origMonoInvoke(g_setExcludeAuto, ctrl, args, &exc);
    }

    // Check if any joystick is currently attached to Player 0.
    exc = nullptr;
    void* boxedCount = g_origMonoInvoke(g_getJoyCount, ctrl, nullptr, &exc);
    if (!boxedCount || exc) return;
    if (*reinterpret_cast<const int32_t*>(g_mono.objectUnbox(boxedCount)) <= 0) return;

    // Detach all joysticks (`Rewired.ControllerType.Joystick == 2`).
    int32_t joyType = 2;
    void* clearArgs[1] = { &joyType };
    exc = nullptr;
    g_origMonoInvoke(g_clearCtrlType, ctrl, clearArgs, &exc);

    // Restore Keyboard as the last active controller so UI prompts stay on KBM.
    exc = nullptr;
    if (void* kb = g_origMonoInvoke(g_getKeyboard, ctrl, nullptr, &exc); kb && !exc) {
        void* setArgs[1] = { kb };
        exc = nullptr;
        g_origMonoInvoke(g_setLastActive, ctrl, setArgs, &exc);
    }
}

// Returns true only during active gameplay (not paused, loading, locked, or in a cutscene).
bool CanInjectGameplayMove() {
    // Read static `CL_GameManager.gMan` and verify its native Unity `m_CachedPtr` is alive.
    uint8_t* gMan = nullptr;
    g_mono.fieldStaticGetValue(g_gmVtable, g_gmInstanceFld, &gMan);
    if (!gMan || !*reinterpret_cast<void**>(gMan + g_off.objCachedPtr)) return false;
    if (*(gMan + g_off.gmPaused) || *(gMan + g_off.gmLoading) ||
        *(gMan + g_off.gmLockPlayer) || *(gMan + g_off.gmLockInput)) {
        return false;
    }

    // Verify `gMan.localPlayer` (`ENT_Player`) is alive and not paused, move-locked, or in a cutscene.
    auto* player = *reinterpret_cast<uint8_t**>(gMan + g_off.gmLocalPlayer);
    if (!player || !*reinterpret_cast<void**>(player + g_off.objCachedPtr)) return false;
    if (*(player + g_off.entPaused) || *(player + g_off.entMoveLocked) ||
        *(player + g_off.entCutscene)) {
        return false;
    }
    return true;
}

// Writes `(sx, sy)` into the `"Move"` entry of `InputManager.vectorInputs` (`List<VectorInput>`).
void InjectMoveVector(uint8_t* inputMgr, float sx, float sy) {
    auto* list = *reinterpret_cast<uint8_t**>(inputMgr + g_off.imVecInputs);
    if (!list) return;

    // Lazily reflect `List<VectorInput>`'s backing `_items` and `_size` offsets on first use.
    if (g_off.listItems == 0 || g_off.listSize == 0) {
        void* listCls = g_mono.objectGetClass(list);
        if (!g_mono.FieldOffset(listCls, "_items", g_off.listItems) ||
            !g_mono.FieldOffset(listCls, "_size",  g_off.listSize)) {
            return;
        }
    }

    // Read the backing array pointer and list length with a sanity bound.
    void* items = *reinterpret_cast<void**>(list + g_off.listItems);
    const int32_t size = *reinterpret_cast<const int32_t*>(list + g_off.listSize);
    if (!items || size <= 0 || size > 64) return;

    // Find the `"Move"` entry and overwrite its `Vector2` field with `(sx, sy)`.
    for (int32_t i = 0; i < size; ++i) {
        auto* vi = *reinterpret_cast<uint8_t**>(
            g_mono.arrayAddrWithSize(items, sizeof(void*), static_cast<uintptr_t>(i)));
        if (!vi) continue;
        void* nameStr = *reinterpret_cast<void**>(vi + g_off.viName);
        if (!nameStr || g_mono.stringLength(nameStr) != 4) continue;
        if (std::memcmp(g_mono.stringChars(nameStr), L"Move", 8) != 0) continue;

        auto* vec = reinterpret_cast<float*>(vi + g_off.viVector);
        vec[0] = sx;
        vec[1] = sy;
        return;
    }
}

// Detour for UnityPlayer.dll's `mono_runtime_invoke` global slot intercepting `InputManager::Update`.
void* __fastcall HookMonoInvoke(void* method, void* obj, void** params, void** exc) {
    // Pass through immediately for all Mono methods other than `InputManager::Update`.
    if (method != g_imUpdate || !obj) {
        return g_origMonoInvoke(method, obj, params, exc);
    }

    // Keep Rewired joysticks detached before `UpdateInputs()` runs.
    auto* self = static_cast<uint8_t*>(obj);
    EnsureRewiredKbmOnly(self);
    void* ret = g_origMonoInvoke(method, obj, params, exc);

    // After `UpdateInputs()`, overwrite `"Move"` with our clamped DirectInput stick if deflected.
    float sx = 0.0f, sy = 0.0f;
    if (CanInjectGameplayMove() && directinput::PollLeftStickClamped(sx, sy)) {
        InjectMoveVector(self, sx, sy);
    }
    return ret;
}

// Reflects `InputManager`, `CL_GameManager`, `ENT_Player`, and Rewired metadata from Mono assemblies.
bool ResolveMono(const unity::MonoApi& mono, void* domain, void* const* images) {
    // Require the optional static-field, boxing, array, and string Mono APIs used by this mod.
    if (!mono.classVtable || !mono.fieldStaticGetValue || !mono.objectGetClass ||
        !mono.objectUnbox || !mono.arrayAddrWithSize || !mono.stringLength || !mono.stringChars) {
        return false;
    }
    g_mono = mono;

    // Look up classes from `Assembly-CSharp` (`images[0]`) and `Rewired_Core` (`images[1]`).
    void* gameImg    = images[0];
    void* rewiredImg = images[1];
    void* imCls      = mono.classFromName(gameImg, "", "InputManager");
    void* viCls      = mono.FindNestedClass(imCls, "VectorInput");
    void* gmCls      = mono.classFromName(gameImg, "", "CL_GameManager");
    void* entCls     = mono.classFromName(gameImg, "", "ENT_Player");
    void* plCls      = mono.classFromName(rewiredImg, "Rewired", "Player");
    void* ctrlCls    = mono.FindNestedClass(plCls, "ControllerHelper");

    // Resolve all managed methods and the `CL_GameManager.gMan` static field handle.
    g_imUpdate       = imCls   ? mono.classGetMethod(imCls, "Update", 0) : nullptr;
    g_setExcludeAuto = ctrlCls ? mono.classGetMethod(ctrlCls, "set_excludeFromControllerAutoAssignment", 1) : nullptr;
    g_getJoyCount    = ctrlCls ? mono.classGetMethod(ctrlCls, "get_joystickCount", 0) : nullptr;
    g_clearCtrlType  = ctrlCls ? mono.classGetMethod(ctrlCls, "ClearControllersOfType", 1) : nullptr;
    g_getKeyboard    = ctrlCls ? mono.classGetMethod(ctrlCls, "get_Keyboard", 0) : nullptr;
    g_setLastActive  = ctrlCls ? mono.classGetMethod(ctrlCls, "SetLastActiveController", 1) : nullptr;
    g_gmVtable       = gmCls   ? mono.classVtable(domain, gmCls) : nullptr;
    g_gmInstanceFld  = gmCls   ? mono.classGetField(gmCls, "gMan") : nullptr;

    // Resolve every required instance field offset and fail if any metadata lookup is missing.
    return g_imUpdate && g_setExcludeAuto && g_getJoyCount && g_clearCtrlType &&
           g_getKeyboard && g_setLastActive && g_gmVtable && g_gmInstanceFld &&
           mono.FieldOffset(imCls,  "player",          g_off.imPlayer)      &&
           mono.FieldOffset(imCls,  "vectorInputs",    g_off.imVecInputs)   &&
           mono.FieldOffset(viCls,  "name",            g_off.viName)        &&
           mono.FieldOffset(viCls,  "vector",          g_off.viVector)      &&
           mono.FieldOffset(plCls,  "controllers",     g_off.plControllers) &&
           mono.FieldOffset(gmCls,  "m_CachedPtr",     g_off.objCachedPtr)  &&
           mono.FieldOffset(gmCls,  "localPlayer",     g_off.gmLocalPlayer) &&
           mono.FieldOffset(gmCls,  "isPaused",        g_off.gmPaused)      &&
           mono.FieldOffset(gmCls,  "loading",         g_off.gmLoading)     &&
           mono.FieldOffset(gmCls,  "lockPlayer",      g_off.gmLockPlayer)  &&
           mono.FieldOffset(gmCls,  "lockPlayerInput", g_off.gmLockInput)   &&
           mono.FieldOffset(entCls, "paused",          g_off.entPaused)     &&
           mono.FieldOffset(entCls, "moveLocked",      g_off.entMoveLocked) &&
           mono.FieldOffset(entCls, "cutsceneMode",    g_off.entCutscene);
}

} // namespace

// Verifies `White Knuckle.exe` and starts the deferred `mod::unity` Mono invoke hook worker.
bool Install() {
    if (!hook::IsHostExecutable(L"White Knuckle.exe")) return false;

    unity::MonoHookSpec spec{};
    spec.assemblies[0] = "Assembly-CSharp";
    spec.assemblies[1] = "Rewired_Core";
    spec.assemblyCount = 2;
    spec.onResolve     = &ResolveMono;
    spec.detour        = &HookMonoInvoke;
    spec.outOrigInvoke = &g_origMonoInvoke;
    return unity::InstallMonoInvokeHook(spec);
}

} // namespace mod::game
