// Shared Unity Mono / IL2CPP bootstrap and helpers across Unity versions (5.x through Unity 6):
// `*_runtime_invoke` slot finder, `scripting_add_internal_call` hook, C API loader,
// deferred assembly-reflection worker, managed object/string/list helpers, and atomic slot swap.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "../headers/unity.h"
#include "../headers/hook.h"

#include <windows.h>
#include <cstring>
#include <iterator>

namespace mod::unity {
namespace {

using AddIcallFn = void(__fastcall*)(const char* name, void* func);

// State passed to the deferred `RuntimeWorkerThread`.
struct WorkerState {
    void* volatile* slot = nullptr; // Unity's global `*_runtime_invoke` function-pointer slot
    HookSpec        spec = {};      // Per-game runtime, assemblies, reflection callback, and detour
};

WorkerState   g_worker{};
AddIcallFn    g_origAddIcall = nullptr; // Trampoline to `scripting_add_internal_call`
IcallFilterFn g_icallFilter  = nullptr; // Per-game icall wrapper filter

// Unique 31-byte masked prologue of `scripting_add_internal_call` in UnityPlayer.dll
// (Unity 2018.2 / 2018.4 Mono), matching `mov rbp, rcx; jbe` (48 8B E9 76) after RIP disp32.
// First 4 stolen instructions (15 bytes) contain zero RIP-relative operands:
//   48 89 5C 24 10    mov  [rsp+0x10], rbx
//   48 89 6C 24 18    mov  [rsp+0x18], rbp
//   56                push rsi
//   48 83 EC 20       sub  rsp, 0x20
constexpr int16_t kAddIcallSig[] = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C,
    0x24, 0x18, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x33,
    0xDB, 0x48, 0x8B, 0xF2, 0x48, 0x39, 0x1D,
    hook::kAny, hook::kAny, hook::kAny, hook::kAny,
    0x48, 0x8B, 0xE9, 0x76
};

// Detour for `scripting_add_internal_call` forwarding each icall registration through `g_icallFilter`.
void __fastcall HookAddIcall(const char* name, void* func) {
    if (g_icallFilter && name && func) {
        func = g_icallFilter(name, func);
    }
    g_origAddIcall(name, func);
}

// Locates `.text` and `.rdata` in `UnityPlayer.dll`, falling back to the host executable (Unity 5.x).
bool GetUnityEngineSections(uint8_t** text, size_t* textSz, uint8_t** rdata, size_t* rdataSz) {
    if (hook::GetModuleSection(L"UnityPlayer.dll", ".text", text, textSz) &&
        hook::GetModuleSection(L"UnityPlayer.dll", ".rdata", rdata, rdataSz)) {
        return true;
    }
    return hook::GetModuleSection(nullptr, ".text", text, textSz) &&
           hook::GetModuleSection(nullptr, ".rdata", rdata, rdataSz);
}

// Typed `GetProcAddress` helper for loading Mono / IL2CPP C API exports.
template <typename T>
T Proc(HMODULE mod, const char* name) {
    return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
}

// Resolves required and optional Mono or IL2CPP C API exports from the runtime DLL.
bool LoadRuntimeApi(HMODULE hMod, Runtime runtime, RuntimeApi& api) {
    api.runtime = runtime;
    if (runtime == Runtime::Il2Cpp) {
        api.getRootDomain             = Proc<decltype(api.getRootDomain)>(hMod, "il2cpp_domain_get");
        api.domainGetAssemblies       = Proc<decltype(api.domainGetAssemblies)>(hMod, "il2cpp_domain_get_assemblies");
        api.threadAttach              = Proc<decltype(api.threadAttach)>(hMod, "il2cpp_thread_attach");
        api.threadDetach              = Proc<decltype(api.threadDetach)>(hMod, "il2cpp_thread_detach");
        api.assemblyGetImage          = Proc<decltype(api.assemblyGetImage)>(hMod, "il2cpp_assembly_get_image");
        api.imageGetName              = Proc<decltype(api.imageGetName)>(hMod, "il2cpp_image_get_name");
        api.classFromName             = Proc<decltype(api.classFromName)>(hMod, "il2cpp_class_from_name");
        api.classGetNestedTypes       = Proc<decltype(api.classGetNestedTypes)>(hMod, "il2cpp_class_get_nested_types");
        api.classGetName              = Proc<decltype(api.classGetName)>(hMod, "il2cpp_class_get_name");
        api.classGetMethod            = Proc<decltype(api.classGetMethod)>(hMod, "il2cpp_class_get_method_from_name");
        api.classGetField             = Proc<decltype(api.classGetField)>(hMod, "il2cpp_class_get_field_from_name");
        api.il2cppFieldGetOffset      = Proc<decltype(api.il2cppFieldGetOffset)>(hMod, "il2cpp_field_get_offset");
        api.il2cppFieldStaticGetValue = Proc<decltype(api.il2cppFieldStaticGetValue)>(hMod, "il2cpp_field_static_get_value");
        api.objectGetClass            = Proc<decltype(api.objectGetClass)>(hMod, "il2cpp_object_get_class");
        api.objectUnbox               = Proc<decltype(api.objectUnbox)>(hMod, "il2cpp_object_unbox");
        api.stringLength              = Proc<decltype(api.stringLength)>(hMod, "il2cpp_string_length");
        api.stringChars               = Proc<decltype(api.stringChars)>(hMod, "il2cpp_string_chars");
        api.runtimeInvoke             = Proc<InvokeFn>(hMod, "il2cpp_runtime_invoke");

        return api.getRootDomain && api.domainGetAssemblies && api.threadAttach && api.threadDetach &&
               api.assemblyGetImage && api.imageGetName && api.classFromName &&
               api.classGetMethod && api.classGetField && api.il2cppFieldGetOffset && api.runtimeInvoke;
    }

    api.getRootDomain       = Proc<decltype(api.getRootDomain)>(hMod, "mono_get_root_domain");
    api.threadAttach        = Proc<decltype(api.threadAttach)>(hMod, "mono_thread_attach");
    api.threadDetach        = Proc<decltype(api.threadDetach)>(hMod, "mono_thread_detach");
    api.assemblyForeach     = Proc<decltype(api.assemblyForeach)>(hMod, "mono_assembly_foreach");
    api.assemblyGetImage    = Proc<decltype(api.assemblyGetImage)>(hMod, "mono_assembly_get_image");
    api.imageGetName        = Proc<decltype(api.imageGetName)>(hMod, "mono_image_get_name");
    api.classFromName       = Proc<decltype(api.classFromName)>(hMod, "mono_class_from_name");
    api.classGetNestedTypes = Proc<decltype(api.classGetNestedTypes)>(hMod, "mono_class_get_nested_types");
    api.classGetName        = Proc<decltype(api.classGetName)>(hMod, "mono_class_get_name");
    api.classGetMethod      = Proc<decltype(api.classGetMethod)>(hMod, "mono_class_get_method_from_name");
    api.classGetField       = Proc<decltype(api.classGetField)>(hMod, "mono_class_get_field_from_name");
    api.fieldGetOffset      = Proc<decltype(api.fieldGetOffset)>(hMod, "mono_field_get_offset");
    api.classVtable         = Proc<decltype(api.classVtable)>(hMod, "mono_class_vtable");
    api.fieldStaticGetValue = Proc<decltype(api.fieldStaticGetValue)>(hMod, "mono_field_static_get_value");
    api.objectGetClass      = Proc<decltype(api.objectGetClass)>(hMod, "mono_object_get_class");
    api.objectUnbox         = Proc<decltype(api.objectUnbox)>(hMod, "mono_object_unbox");
    api.arrayAddrWithSize   = Proc<decltype(api.arrayAddrWithSize)>(hMod, "mono_array_addr_with_size");
    api.stringLength        = Proc<decltype(api.stringLength)>(hMod, "mono_string_length");
    api.stringChars         = Proc<decltype(api.stringChars)>(hMod, "mono_string_chars");
    api.runtimeInvoke       = Proc<InvokeFn>(hMod, "mono_runtime_invoke");

    // Require only the core reflection and invoke APIs; optional helpers are checked by callers.
    return api.getRootDomain && api.threadAttach && api.threadDetach &&
           api.assemblyForeach && api.assemblyGetImage && api.imageGetName &&
           api.classFromName && api.classGetMethod && api.classGetField &&
           api.fieldGetOffset && api.runtimeInvoke;
}

// Finds the loaded Mono (`mono-2.0-bdwgc.dll`, `mono-2.0-sgen.dll`, `mono.dll`) or IL2CPP runtime module.
HMODULE FindRuntimeModule(Runtime runtime) {
    if (runtime == Runtime::Il2Cpp) {
        return GetModuleHandleW(L"GameAssembly.dll");
    }
    if (HMODULE h = GetModuleHandleW(L"mono-2.0-bdwgc.dll")) return h;
    if (HMODULE h = GetModuleHandleW(L"mono-2.0-sgen.dll"))  return h;
    return GetModuleHandleW(L"mono.dll");
}

// Context used while collecting assembly image handles by name.
struct AssemblySearch {
    const RuntimeApi*  api;
    const char* const* names;
    uint32_t           count;
    void*              images[kMaxAssemblies];
    uint32_t           found;
};

// Matches an assembly image name with or without a trailing `.dll` suffix (Mono vs IL2CPP).
bool ImageNameMatches(const char* actual, const char* wanted) {
    if (!actual || !wanted) return false;
    if (std::strcmp(actual, wanted) == 0) return true;
    const size_t wlen = std::strlen(wanted);
    return std::strncmp(actual, wanted, wlen) == 0 && std::strcmp(actual + wlen, ".dll") == 0;
}

// Records `assembly`'s image if its name matches any unresolved slot in `ctx->names`.
void __cdecl MatchAssemblyCb(void* assembly, void* ud) {
    auto* ctx = static_cast<AssemblySearch*>(ud);
    if (!ctx || !assembly || ctx->found >= ctx->count) return;

    void* img = ctx->api->assemblyGetImage(assembly);
    if (!img) return;
    const char* name = ctx->api->imageGetName(img);
    if (!name) return;

    for (uint32_t i = 0; i < ctx->count; ++i) {
        if (!ctx->images[i] && ImageNameMatches(name, ctx->names[i])) {
            ctx->images[i] = img;
            ++ctx->found;
        }
    }
}

// Background worker that waits for Mono/IL2CPP + target assemblies, runs reflection, and swaps the invoke slot.
DWORD WINAPI RuntimeWorkerThread(LPVOID) {
    const HookSpec& spec = g_worker.spec;
    void* volatile* slot = g_worker.slot;
    if (!slot || !spec.onResolve || !spec.detour || spec.assemblyCount == 0 ||
        spec.assemblyCount > kMaxAssemblies) {
        return 0;
    }

    // Wait until Unity loads its Mono (`mono-2.0-bdwgc.dll` / `mono.dll`) or IL2CPP (`GameAssembly.dll`) runtime.
    HMODULE hMod = nullptr;
    for (uint32_t i = 0; i < spec.maxRetries && !hMod; ++i) {
        hMod = FindRuntimeModule(spec.runtime);
        if (!hMod) Sleep(spec.retryDelayMs);
    }
    if (!hMod) return 0;

    // Load C API exports and capture the real `*_runtime_invoke` address.
    RuntimeApi api{};
    if (!LoadRuntimeApi(hMod, spec.runtime, api)) return 0;
    void* origInvoke = reinterpret_cast<void*>(api.runtimeInvoke);

    // Wait until the root domain exists and Unity has populated `*slot`.
    void* dom = nullptr;
    for (uint32_t i = 0; i < spec.maxRetries && (!dom || *slot != origInvoke); ++i) {
        dom = api.getRootDomain();
        if (!dom || *slot != origInvoke) Sleep(spec.retryDelayMs);
    }
    if (!dom || *slot != origInvoke) return 0;

    // Attach this worker thread to the runtime domain before calling reflection APIs.
    void* thread = api.threadAttach(dom);
    if (!thread) return 0;

    // Poll until all requested assemblies (e.g. `Assembly-CSharp`) are loaded.
    AssemblySearch ctx{ &api, spec.assemblies, spec.assemblyCount, {}, 0 };
    for (uint32_t i = 0; i < spec.maxRetries && ctx.found < ctx.count; ++i) {
        if (spec.runtime == Runtime::Il2Cpp) {
            size_t asmCount = 0;
            if (void** asms = api.domainGetAssemblies(dom, &asmCount)) {
                for (size_t j = 0; j < asmCount && ctx.found < ctx.count; ++j) {
                    MatchAssemblyCb(asms[j], &ctx);
                }
            }
        } else {
            api.assemblyForeach(&MatchAssemblyCb, &ctx);
        }
        if (ctx.found < ctx.count) Sleep(spec.retryDelayMs);
    }

    // Invoke the game-specific reflection callback while still attached to the runtime.
    bool ok = false;
    if (ctx.found == ctx.count) {
        ok = spec.onResolve(api, dom, ctx.images);
    }

    // Detach cleanly before exiting the thread.
    api.threadDetach(thread);

    // Publish the original invoke pointer and atomically swap Unity's global slot.
    if (ok) {
        if (spec.outOrigInvoke) *spec.outOrigInvoke = api.runtimeInvoke;
        hook::PatchPointerSlot(slot, origInvoke, reinterpret_cast<void*>(spec.detour));
    }
    return 0;
}

} // namespace

// Resolves a managed field's byte offset within `cls`; returns false if not found.
bool RuntimeApi::FieldOffset(void* cls, const char* name, uint32_t& outOffset) const {
    void* f = (cls && classGetField) ? classGetField(cls, name) : nullptr;
    if (!f) {
        outOffset = 0;
        return false;
    }
    if (runtime == Runtime::Il2Cpp) {
        outOffset = il2cppFieldGetOffset ? static_cast<uint32_t>(il2cppFieldGetOffset(f)) : 0;
    } else {
        outOffset = fieldGetOffset ? fieldGetOffset(f) : 0;
    }
    return outOffset != 0;
}

// Finds a nested class by exact name inside `parentCls`.
void* RuntimeApi::FindNestedClass(void* parentCls, const char* name) const {
    if (!parentCls || !name || !classGetNestedTypes || !classGetName) return nullptr;
    void* iter = nullptr;
    while (void* nested = classGetNestedTypes(parentCls, &iter)) {
        const char* n = classGetName(nested);
        if (n && std::strcmp(n, name) == 0) return nested;
    }
    return nullptr;
}

// Reads a static field value under either Mono (`vtable` + `field`) or IL2CPP (`field`).
void RuntimeApi::GetStaticField(void* vtable, void* field, void* outValue) const {
    if (!field || !outValue) return;
    if (runtime == Runtime::Il2Cpp) {
        if (il2cppFieldStaticGetValue) il2cppFieldStaticGetValue(field, outValue);
    } else if (vtable && fieldStaticGetValue) {
        fieldStaticGetValue(vtable, field, outValue);
    }
}

// Checks whether a managed string equals `lit` (uses C API when exported, else x64 Mono/IL2CPP layout).
bool RuntimeApi::StringEquals(void* str, const wchar_t* lit, int32_t len) const {
    if (!str || !lit || len < 0) return false;
    const int32_t actualLen = stringLength
        ? stringLength(str)
        : *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(str) + 0x10);
    if (actualLen != len) return false;
    const wchar_t* chars = stringChars
        ? stringChars(str)
        : reinterpret_cast<const wchar_t*>(static_cast<const uint8_t*>(str) + 0x14);
    return chars && std::memcmp(chars, lit, static_cast<size_t>(len) * sizeof(wchar_t)) == 0;
}

// Checks whether a managed string starts with `prefix` (uses C API when exported, else x64 layout).
bool RuntimeApi::StringStartsWith(void* str, const wchar_t* prefix, int32_t len) const {
    if (!str || !prefix || len < 0) return false;
    const int32_t actualLen = stringLength
        ? stringLength(str)
        : *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(str) + 0x10);
    if (actualLen < len) return false;
    const wchar_t* chars = stringChars
        ? stringChars(str)
        : reinterpret_cast<const wchar_t*>(static_cast<const uint8_t*>(str) + 0x14);
    return chars && std::memcmp(chars, prefix, static_cast<size_t>(len) * sizeof(wchar_t)) == 0;
}

// Lazily reflects `_items`, `_size`, and `Clear` from a `List<T>` instance's runtime class.
bool ManagedList::Reflect(const RuntimeApi& api, void* listObj) {
    if (itemsOff != 0 && sizeOff != 0) return true;
    if (!listObj || !api.objectGetClass) return false;
    void* cls = api.objectGetClass(listObj);
    if (!cls) return false;
    clearMtd = api.classGetMethod(cls, "Clear", 0);
    return api.FieldOffset(cls, "_items", itemsOff) && api.FieldOffset(cls, "_size", sizeOff);
}

// Returns the current element count of `listObj`.
int32_t ManagedList::Count(const void* listObj) const {
    if (!listObj || sizeOff == 0) return 0;
    return *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(listObj) + sizeOff);
}

// Returns the reference element at `index` from `listObj`'s backing `_items` array.
void* ManagedList::GetPtr(const RuntimeApi& api, const void* listObj, int32_t index) const {
    if (!listObj || itemsOff == 0 || sizeOff == 0 || !api.arrayAddrWithSize || index < 0) return nullptr;
    if (index >= Count(listObj)) return nullptr;
    void* items = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(listObj) + itemsOff);
    if (!items) return nullptr;
    return *reinterpret_cast<void**>(
        api.arrayAddrWithSize(items, sizeof(void*), static_cast<uintptr_t>(index)));
}

// Invokes `Clear()` on `listObj` when non-empty.
void ManagedList::Clear(InvokeFn invoke, void* listObj) const {
    if (!invoke || !listObj || !clearMtd || Count(listObj) <= 0) return;
    void* exc = nullptr;
    invoke(clearMtd, listObj, nullptr, &exc);
}

// Checks whether a `UnityEngine.Object` pointer is non-null and backed by a live native `m_CachedPtr`.
bool IsObjectAlive(const uint8_t* obj, uint32_t cachedPtrOffset) {
    return obj != nullptr && *reinterpret_cast<void* const*>(obj + cachedPtrOffset) != nullptr;
}

// Checks whether an x64 `MonoString` / `Il2CppString` (+0x10 len, +0x14 UTF-16LE chars) starts with `prefix`.
bool ManagedStringStartsWith(const void* str, const wchar_t* prefix, int32_t len) {
    if (!str || !prefix || len < 0) return false;
    const auto* p = static_cast<const uint8_t*>(str);
    const int32_t actualLen = *reinterpret_cast<const int32_t*>(p + 0x10);
    return actualLen >= len &&
           std::memcmp(p + 0x14, prefix, static_cast<size_t>(len) * sizeof(wchar_t)) == 0;
}

// Scans Unity `.text` for the `GetProcAddress`/`LookupSymbol(..., "<sym>")` store into its global slot.
void* volatile* FindInvokeSlot(
    uint8_t* text, size_t textSz, uint8_t* rdata, size_t rdataSz, Runtime runtime) {
    // Locate the NUL-terminated `"mono_runtime_invoke"` or `"il2cpp_runtime_invoke"` string in `.rdata`.
    const char* sym    = (runtime == Runtime::Il2Cpp) ? "il2cpp_runtime_invoke" : "mono_runtime_invoke";
    const size_t symSz = std::strlen(sym) + 1;
    uint8_t* str = hook::FindPattern(rdata, rdataSz, reinterpret_cast<const uint8_t*>(sym), symSz);
    if (!str || textSz < 19) return nullptr;

    uint8_t* textEnd = text + textSz;
    for (uint8_t* p = text; p + 19 <= textEnd; ++p) {
        // Match `lea rdx, [rip + disp32]` (48 8D 15) referencing the symbol string.
        if (p[0] != 0x48 || p[1] != 0x8D || p[2] != 0x15) continue;
        if (hook::ResolveRel32(p + 3) != str) continue;

        // Match `call rel32; mov [rip+disp32], rax`, allowing 0..8 bytes between `lea rdx`
        // and `call` (e.g. Unity 2018/2020 emit `xor r8d, r8d` between them; Unity 6 emits it before).
        for (size_t gap = 0; gap <= 8 && p + 19 + gap <= textEnd; ++gap) {
            if (p[7 + gap] == 0xE8 &&
                p[12 + gap] == 0x48 && p[13 + gap] == 0x89 && p[14 + gap] == 0x05) {
                return hook::ResolveRel32As<void* volatile*>(p + 15 + gap);
            }
        }

        // Unity 5.x / 2017.x constructs a `core::string` around the symbol before `LookupSymbol`,
        // placing `mov [rip+disp32], rax` up to ~96 bytes after `lea rdx` following at least one `call`.
        bool sawCall = false;
        for (size_t off = 7; off <= 96 && p + off + 7 <= textEnd; ++off) {
            if (p[off] == 0x48 && p[off + 1] == 0x8D && p[off + 2] == 0x15) break;
            if (p[off] == 0xE8) sawCall = true;
            if (sawCall && p[off] == 0x48 && p[off + 1] == 0x89 && p[off + 2] == 0x05) {
                return hook::ResolveRel32As<void* volatile*>(p + off + 3);
            }
        }
    }
    return nullptr;
}

// Mono convenience wrapper around `FindInvokeSlot`.
void* volatile* FindMonoInvokeSlot(
    uint8_t* text, size_t textSz, uint8_t* rdata, size_t rdataSz) {
    return FindInvokeSlot(text, textSz, rdata, rdataSz, Runtime::Mono);
}

// Spawns the deferred reflection worker targeting an already-located `invokeSlot`.
bool InstallInvokeHook(void* volatile* invokeSlot, const HookSpec& spec) {
    if (!invokeSlot || !spec.onResolve || !spec.detour) return false;
    g_worker.slot = invokeSlot;
    g_worker.spec = spec;
    HANDLE thread = CreateThread(nullptr, 0, &RuntimeWorkerThread, nullptr, 0, nullptr);
    if (!thread) return false;
    CloseHandle(thread);
    return true;
}

// Locates Unity's runtime invoke slot (`UnityPlayer.dll` or host exe) and starts the deferred hook worker.
bool InstallInvokeHook(const HookSpec& spec) {
    uint8_t *text = nullptr, *rdata = nullptr;
    size_t textSz = 0, rdataSz = 0;
    if (!GetUnityEngineSections(&text, &textSz, &rdata, &rdataSz)) return false;
    return InstallInvokeHook(FindInvokeSlot(text, textSz, rdata, rdataSz, spec.runtime), spec);
}

// Mono convenience wrappers around `InstallInvokeHook`.
bool InstallMonoInvokeHook(const MonoHookSpec& spec) { return InstallInvokeHook(spec); }
bool InstallMonoInvokeHook(void* volatile* monoInvokeSlot, const MonoHookSpec& spec) {
    return InstallInvokeHook(monoInvokeSlot, spec);
}

// Hooks `UnityPlayer.dll`'s `scripting_add_internal_call` synchronously to filter Unity icall registrations.
bool InstallIcallHook(IcallFilterFn filter) {
    if (!filter) return false;
    uint8_t *text = nullptr, *rdata = nullptr;
    size_t textSz = 0, rdataSz = 0;
    if (!GetUnityEngineSections(&text, &textSz, &rdata, &rdataSz)) return false;

    uint8_t* addIcall = hook::FindPatternMasked(text, textSz, kAddIcallSig, std::size(kAddIcallSig));
    if (!addIcall) return false;

    void* tramp = nullptr;
    if (!hook::InstallInlineHook(addIcall, 15, reinterpret_cast<void*>(&HookAddIcall), &tramp)) {
        return false;
    }
    g_origAddIcall = reinterpret_cast<AddIcallFn>(tramp);
    g_icallFilter  = filter;
    return true;
}

} // namespace mod::unity
