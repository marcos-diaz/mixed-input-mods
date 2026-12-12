// Shared Unity Mono / IL2CPP bootstrap: `*_runtime_invoke` slot finder, C API loader,
// deferred assembly-reflection worker, and atomic pointer-slot hook installation.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "../headers/unity.h"
#include "../headers/hook.h"

#include <windows.h>
#include <cstring>

namespace mod::unity {
namespace {

// State passed to the deferred `RuntimeWorkerThread`.
struct WorkerState {
    void* volatile* slot = nullptr; // UnityPlayer's global `*_runtime_invoke` function-pointer slot
    HookSpec        spec = {};      // Per-game runtime, assemblies, reflection callback, and detour
};

WorkerState g_worker{};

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

    // Wait until Unity loads `mono-2.0-bdwgc.dll` (Mono) or `GameAssembly.dll` (IL2CPP).
    const wchar_t* dllName = (spec.runtime == Runtime::Il2Cpp) ? L"GameAssembly.dll" : L"mono-2.0-bdwgc.dll";
    HMODULE hMod = nullptr;
    for (uint32_t i = 0; i < spec.maxRetries && !hMod; ++i) {
        hMod = GetModuleHandleW(dllName);
        if (!hMod) Sleep(spec.retryDelayMs);
    }
    if (!hMod) return 0;

    // Load C API exports and capture the real `*_runtime_invoke` address.
    RuntimeApi api{};
    if (!LoadRuntimeApi(hMod, spec.runtime, api)) return 0;
    void* origInvoke = reinterpret_cast<void*>(api.runtimeInvoke);

    // Wait until the root domain exists and UnityPlayer has populated `*slot`.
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

    // Publish the original invoke pointer and atomically swap UnityPlayer's global slot.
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

// Scans UnityPlayer `.text` for the `GetProcAddress(..., "<sym>")` store into its global slot.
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

// Locates `UnityPlayer.dll`'s runtime invoke slot and starts the deferred hook worker.
bool InstallInvokeHook(const HookSpec& spec) {
    uint8_t *text = nullptr, *rdata = nullptr;
    size_t textSz = 0, rdataSz = 0;
    if (!hook::GetModuleSection(L"UnityPlayer.dll", ".text", &text, &textSz) ||
        !hook::GetModuleSection(L"UnityPlayer.dll", ".rdata", &rdata, &rdataSz)) {
        return false;
    }
    return InstallInvokeHook(FindInvokeSlot(text, textSz, rdata, rdataSz, spec.runtime), spec);
}

// Mono convenience wrappers around `InstallInvokeHook`.
bool InstallMonoInvokeHook(const MonoHookSpec& spec) { return InstallInvokeHook(spec); }
bool InstallMonoInvokeHook(void* volatile* monoInvokeSlot, const MonoHookSpec& spec) {
    return InstallInvokeHook(monoInvokeSlot, spec);
}

} // namespace mod::unity
