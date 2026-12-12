# AGENTS.md — Adding Game Support to `mixed-input-mods`

This guide helps coding agents add analog DirectInput left-stick movement support for new games while keeping the game in **Keyboard & Mouse (KBM)** mode.

---

## 1. Project Goal & Principles

- **Core mechanism**: Intercept the game's KBM movement evaluation path and inject analog `(x, y)` floats polled from a non-XInput DirectInput8 gamepad left stick—**without** switching the game's UI/HUD to gamepad mode and **without** touching mouse aim/camera logic.
- **DirectInput only**: DirectInput is used because most modern PC games ignore it in favor of XInput, avoiding conflicts with native gamepad handling.
- **Minimal, bloat-free code**: Each game is a single self-contained file `src/<game_id>.cpp` (~70–270 lines). Do not add frameworks, config parsers, logging files, or dead code. Every offset, signature, and instruction boundary must be verified directly from disassembly/decompilation—never guessed.
- **Boundaries**:
  - Operate strictly at runtime via side-by-side DLL loading; never modify or patch game executables on disk.
  - Never bypass, disable, or circumvent DRM, anti-tamper, or anti-cheat protections.

---

## 2. Repository Structure

| Path | Role |
| :--- | :--- |
| `Makefile` | Game registry (`$(call game, <id>, <hook>, <exe>)`), MinGW-w64 build rules, `verify` check, and `install.txt` generation. |
| `README.md` | Supported games table (alphabetical by title), architecture overview, dev commands, and legal notes. |
| `src/headers/game.h` | Declares `bool mod::game::Install();` (the sole entrypoint each game module implements). |
| `src/headers/gamepad.h` | Declares `mod::directinput::PollLeftStick` and `PollLeftStickClamped` (unit-circle clamp). |
| `src/headers/hook.h` | Declares PE/scanning/patching helpers (`IsHostExecutable`, `GetModuleSection`, `GetTextSection`, `GetCodeSection`, `IsReadableRegion`, `FindPattern`, `FindPatternSafe`, `FindPatternMasked`, `ResolveRel32`/`ResolveRel32As`, `WriteAbsJmp`, `PatchAbsJmp`, `InstallInlineHook`, `PatchPointerSlot`). |
| `src/headers/spec.h` | Declares `HookFrame` and the declarative `GameSpec` / `mod::spec::Install()` API used by native game modules. |
| `src/headers/unity.h` | Declares `mod::unity` (`MonoApi`, `MonoHookSpec`, `FindMonoInvokeSlot`, `InstallMonoInvokeHook`) for Unity Mono games. |
| `src/lib/dllmain.cpp` | `DllMain` calling `mod::game::Install()` on `DLL_PROCESS_ATTACH` (linked into `dinput8` and `version` builds). |
| `src/lib/gamepad.cpp` | DirectInput8 device discovery (excludes XInput via RawInput `IG_` VID/PID), window-focus gating, and normalized stick polling. |
| `src/lib/hook.cpp` | PE section lookup, exact/masked/safe scanning, `rel32` resolution, pointer-slot swaps, and x64 inline trampoline installation. |
| `src/lib/spec.cpp` | ABI-agnostic Win64 `HookFrame` trampolines (`InlinePre`, `InlinePost`, `PointerSlotPost`, `StubReturnZero`, `MidBranchGuard`) and `GameSpec` resolver/runner. |
| `src/lib/unity.cpp` | Shared Unity Mono bootstrap: `UnityPlayer.dll` `mono_runtime_invoke` slot finder, `mono-2.0-bdwgc.dll` C API loader, deferred assembly-reflection worker, and atomic slot swap. |
| `src/lib/dinput8.{cpp,def}` | Transparent forwarding proxy for all 6 `System32\dinput8.dll` exports. |
| `src/lib/version.{cpp,def}` | Transparent forwarding proxy for all 17 `System32\version.dll` exports. |
| `src/lib/winmm.{cpp,def}` | Transparent forwarding proxy for all 180 `System32\winmm.dll` exports. |
| `src/lib/reframework.cpp` | Native REFramework plugin entrypoint (`reframework_plugin_initialize` → `mod::game::Install()`). |
| `src/<game_id>.cpp` | Per-game hook implementation. |

---

## 3. Shared Core API & Critical Constraints

### `mod::directinput::PollLeftStick(float& outX, float& outY)`
- Returns `true` **only** when the game window is focused (`GetForegroundWindow()` matches current PID) **and** stick deflection is non-zero (`outX != 0.0f || outY != 0.0f`).
- Output range is `[-1.0f, 1.0f]` with **0 deadzone**, **`+X = Right`**, and **`+Y = Up / Forward`** (DirectInput's inverted Y axis is already flipped).
- Lazily loads `System32\dinput8.dll` on first call (safe even when this mod *is* `dinput8.dll`), retries device enumeration every 2 s, and auto-reacquires on loss.
- **When it returns `false`**, leave the game's original keyboard/WASD output untouched so WASD continues working normally.

### `mod::spec` declarative runner
- See **Section 4** below for the `GameSpec`-first priority rules and the full catalog of supported abstractions.

### Loader-Lock & Static-Linking Constraints
- For `dinput8` and `version` builds, `mod::game::Install()` executes inside `DllMain(DLL_PROCESS_ATTACH)` under the Windows loader lock. Keep `Install()` strictly limited to inspecting already-mapped host memory (`GetModuleHandleW`, `GetModuleFileNameW`, `FindPattern`, `VirtualProtect`, `VirtualAlloc`, `FlushInstructionCache`). Never call `LoadLibrary`, `PollLeftStick`, COM, or blocking waits inside `DllMain`.
- If runtime metadata or code is initialized after `DllMain`, set `GameSpec::deferred = true` (see `src/pragmata.cpp`, `src/dying_light_2.cpp`) or spawn a background thread with Win32 `CreateThread` / use the `reframework` target.
- Use Win32 primitives (`CreateThread`, `Sleep`, `Interlocked*`) instead of `<thread>`/`<mutex>` so the DLL stays statically self-contained and passes `make verify` (zero `libgcc`, `libstdc++`, `winpthread`, or `mcfgthread` DLL imports).

---

## 4. Prioritizing `GameSpec` & Current Abstractions

Always aim for a **declarative `mod::spec::GameSpec`** (`src/headers/spec.h`) before writing any custom C++ hook code. Follow this strict priority ladder:

1. **Pure `GameSpec` (highest priority)** — zero custom detours or helpers; `Install()` is just `return spec::Install(kSpec);` (e.g., `horizon_forbidden_west`, `enshrouded`, `resident_evil_2`, `pragmata`, `horizon_zero_dawn`).
2. **`GameSpec` + `ActionAxisSpec::isAllowed` predicate** — use for per-action scalar getters (`float GetAction(mgr, actionId)`) where only the menu/context/binding container check requires custom traversal (e.g., `the_witcher_3`, `dying_light_2`).
3. **`GameSpec` + `HookSpec::custom` callback** — use when symbol discovery and Win64 ABI hooking fit `GameSpec`, but the injection itself needs specialized logic such as runtime-indexed bitmasks or lazy helper calls (e.g., `dead_space`).
4. **Shared runtime helper / direct `mod::hook` (last resort)** — only when the target runtime is non-native (e.g., Unity Mono C# JIT reflection via `mod::unity::InstallMonoInvokeHook` in `dusk` and `white_knuckle`).

**Rules for going beyond pure `GameSpec`:**
- First check the abstraction table below to confirm no existing `GameSpec` feature already covers the need.
- When a non-`GameSpec` pattern repeats across 2+ games, prefer generalizing `src/headers/spec.h` + `src/lib/spec.cpp` instead of duplicating boilerplate.
- **Every non-`GameSpec` function/block** (custom callbacks, `isAllowed` predicates, helpers, manual detours, or non-`GameSpec` `Install()`) **must have a `///` docstring explaining what it does and specifically why `GameSpec` alone cannot express it.**

### Current `GameSpec` Abstractions (`src/headers/spec.h`)

| Layer | Abstraction | Capabilities |
| :--- | :--- | :--- |
| **Lifecycle** | `GameSpec` | Host `exeName` guard; `deferred = true` background `CreateThread` retry loop (`retryDelayMs`, `maxRetries`) for late-loaded DLLs, unpacked `.xcode`, or runtime vtables. |
| **Symbols** | `SymbolSpec` | `Pattern` / `PatternMasked` (`hook::kAny` wildcards, `moduleName`, `sectionName` with `.xcode`→`.text` fallback, `safeScan`, `optional`, `backOffset`, `checkByte0..1`, `minTailBytes`); `Rel32From`; `OffsetFrom`; `DerefChain` (`IsReadableRegion`-guarded pointer hops). |
| **Validation** | `AssertSpec` | `Equal` (`syms[a] == syms[b]`) and `DerefEqual` (`*(void**)syms[a] == syms[b]`) checked before patching any code. |
| **Hook Modes** | `HookKind` | `InlinePre` (pre-call `HookFrame`, tail-jump to trampoline); `InlinePost` (post-call `HookFrame` via Win32-TLS shadow return stack, arbitrary Win64 stack args); `PointerSlotPost` (atomic vtable/global swap); `StubReturnZero` (`xor eax, eax; ret`); `MidBranchGuard` (non-clobbering mid-function branch guard preserving stolen non-RIP instructions, flags, and all regs). |
| **Gates & Filters** | `PreGateSpec`, `FilterSpec`, `nonNullArgs` | Pre-call `uint8_t(void*)` gate (`expectZero`); direct `Arg0..7`/`RetVal`/`RetAddr` equality vs. constant or symbol (`mask32`); dereferenced struct-field equality (`deref`, `derefOffset`, `derefSize` = 1/4/8 bytes); `nonNullArgs` bitmask. |
| **Stick Modifiers** | `clampCircle`, `ScaleSpec` | Unit-circle radial clamping (`PollLeftStickClamped`); per-object float scale (`*(float*)(base + offset)`). |
| **Scalar/Struct Writes** | `WriteOp` | `StoreF32` (`StickX`/`StickY`); `StoreU8` (`Const`); `SetArgPtr` (`StickVec2A`/`StickVec2B` per-thread scratch); `SetRetF32` (`xmm0`). |
| **Action-Query Dispatch** | `ActionAxisSpec` | Per-action float return (`xmm0`) for `SignedXY` (2 signed axes) or `HalfAxes4` (4 positive half-axes `+Y/-Y/+X/-X`); direct or dereferenced `actionId`; constant or symbol-resolved IDs (`idsFromSyms`); `ReturnMerge::Replace` or `Max`; `zeroIfBlocked`; optional `ActionAllowedFn` predicate. |
| **Escape Hatch** | `HookSpec::custom` | `void(HookFrame&, const ResolvedSyms&)` callback receiving all Win64 args, return values, and resolved symbols. |

---

## 5. Choosing the Delivery / Hook Method

Inspect the game executable's PE import table (and existing files in the game directory) to pick the `Makefile` hook type:

| Method | Output DLL | Install location | When to choose |
| :--- | :--- | :--- | :--- |
| `version` | `version.dll` | Next to `<exe>` | Default choice when the game imports `version.dll` and has no conflicting `version.dll` in its folder. |
| `dinput8` | `dinput8.dll` | Next to `<exe>` | Use when the game imports `dinput8.dll` and does not rely on another `dinput8.dll` loader (such as REFramework). |
| `winmm` | `winmm.dll` | Next to `<exe>` | Use when the game (or a statically imported game DLL) imports `winmm.dll` instead of `version.dll`/`dinput8.dll`. |
| `reframework` | `mixed_input.dll` | `reframework\plugins\` | Use for RE Engine games that already use REFramework (`dinput8.dll`), or when initialization must wait until `reframework_plugin_initialize`. |

---

## 6. Analysis & Hooking Playbook

### Step 1: Locate the KBM movement evaluation path
1. Search strings, RTTI, or symbols for movement actions and input systems (e.g., `MoveForward`, `Strafe`, `GI_AxisLeftX`, `EIAThrottle`, `AnalogStick`, `InputManager`, `KeyboardKeyVec2Element`, `WASD`).
2. Trace where digital keyboard movement keys (W/A/S/D) are translated into float axes `(x, y)` or written into an input/movement state struct.
3. Prefer hooking **inside or right after the KBM path** (downstream of the game's input-device switcher, upstream of character locomotion), so:
   - The UI/HUD remains in KBM mode.
   - Mouse look/aim is untouched.
   - Keyboard WASD still works whenever the stick is centered.

### Step 2: Check axis conventions & scaling
- `PollLeftStick(stickX, stickY)` produces `+X = Right`, `+Y = Forward`.
- Verify in disassembly whether the game expects `(X, Y)` or `(Y, X)` (e.g., *Dead Space* injects `stickY` into `EIAThrottle` and `stickX` into `EIAStrafe`), whether either axis is negated, and whether the game applies a per-binding scale factor (e.g., *Pragmata* multiplies by `*(float*)(self + 0x18)`).

### Step 3: Preserve menu / cutscene / input-lock gating
Never inject movement during menus, pause screens, dialogue, cutscenes, or locked-input states.

---

## 7. Signature & Detour Safety Checklist

Before finalizing `src/<game_id>.cpp`, verify every item:

1. **Uniqueness**: Every byte pattern matches **exactly once** in the target section (`.text` or `.xcode`).
2. **Avoid brittle displacements**: Do not embed RIP-relative `disp32` bytes in a signature unless required; use `FindPatternMasked` with `hook::kAny` when skipping displacements mid-signature, or end the signature immediately before the 4-byte displacement, check remaining section bounds (`>= 4`), and decode via `hook::ResolveRel32` / `hook::ResolveRel32As<T>`.
3. **Mid-function matches**: When subtracting a non-zero offset from a match (`target = match - kSigOffset`), guard against underflow (`match < codeStart + kSigOffset`) and sanity-check the prologue bytes at `target`.
4. **Prologue stealing**: Document the exact first `patchLen` stolen instructions (hex + mnemonics) in a comment above the signature, confirming `patchLen >= 14`, exact instruction boundary, and **zero RIP-relative instructions**.
5. **Exact Win64 ABI**: Declare detours `__fastcall` with the exact parameter count and types (including float/double register args and stack args beyond 4).
6. **Defensive pointers & fallback**: Null-check output/context pointers before dereferencing, and preserve original return values and behavior whenever `PollLeftStick` returns `false`.

---

## 8. Step-by-Step: Adding a New Game

1. **Implement `src/<game_id>.cpp`**
   - Use lowercase `snake_case` for `<game_id>` (e.g., `dead_space`, `resident_evil_2`).
   - Start the file with a brief 2–4 line header comment naming the game, executable, engine, hooked function(s), and mechanism.
   - Keep all internals in `namespace mod::game { namespace { ... } }` and expose only `bool mod::game::Install()`.
   - Include `"headers/game.h"` and `"headers/spec.h"` (add `"headers/gamepad.h"` / `"headers/hook.h"` when using a custom callback or direct engine hook). If including `<windows.h>`, define `_WIN32_WINNT 0x0601` and `WIN32_LEAN_AND_MEAN` first.
   - Prefer a pure `mod::spec::GameSpec` definition. Whenever a game requires any code beyond the `GameSpec` definition (custom callbacks, helper functions, or a non-`GameSpec` engine hook), add a `///` docstring on each such block explaining why it is needed and why `GameSpec` alone cannot express it.

2. **Register in `Makefile`**
   - Add one line to the `# Game registry` section (keep alphabetical order by `<game_id>`):
     ```makefile
     $(eval $(call game, <game_id>, <dinput8|version|reframework>, <relative_exe_path>))
     ```
   - `<relative_exe_path>` is used verbatim in the generated `build/<game_id>/install.txt` (e.g. `re2.exe` or `bin\x64_dx12\witcher3.exe`).

3. **Update `README.md`**
   - Insert a row in `## Supported Games` (keep alphabetical order by `Title`):
     ```markdown
     | <Game Title> | <Engine> | `<dinput8.dll|version.dll|REFramework>` | `<SteamAppID>` | [<SteamBuildID>](https://steamdb.info/app/<SteamAppID>/patchnotes/) | <Mon YYYY> |
     ```

4. **Build and verify**
   - Build the new target and confirm **zero compiler warnings** (`-std=c++17 -O2 -Wall -Wextra`):
     ```sh
     make <game_id>
     ```
   - Verify all targets build cleanly and contain no dynamic MinGW runtime DLL dependencies (`libgcc`, `libstdc++`, `winpthread`, `mcfgthread`):
     ```sh
     make verify
     ```
   - Inspect `build/<game_id>/install.txt` to confirm the destination instructions are accurate. (`build/` is gitignored.)

5. **In-game verification checklist**
   - Game launches cleanly with the DLL installed; Steam Input is disabled for the game.
   - HUD/UI prompts stay in KBM mode while moving with the DirectInput left stick (no flicker to controller glyphs).
   - Analog speed scales smoothly from slow walk to full run in all 360° directions (no inverted or swapped X/Y axes).
   - Keyboard WASD still moves normally when the stick is centered.
   - Mouse camera/aim works simultaneously without fighting, deadzone artifacts, or stutter.
   - Menus, pause screens, cutscenes, and unfocused windows ignore stick input.
   - Alternate locomotion states (aiming, crouching, sprinting, climbing, swimming, mounts/vehicles) behave properly.
