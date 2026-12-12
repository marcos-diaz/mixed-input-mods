#pragma once

#include <cstddef>
#include <cstdint>

namespace mod::unity {

enum class Runtime { Mono, Il2Cpp };

using InvokeFn     = void*(__fastcall*)(void* method, void* obj, void** params, void** exc);
using MonoInvokeFn = InvokeFn;

/// Resolved Mono (`mono-2.0-bdwgc.dll`) or IL2CPP (`GameAssembly.dll`) C API pointers and helpers.
struct RuntimeApi {
    Runtime        runtime = Runtime::Mono;
    void*          (__cdecl* getRootDomain)() = nullptr;
    void*          (__cdecl* threadAttach)(void* domain) = nullptr;
    void           (__cdecl* threadDetach)(void* thread) = nullptr;
    void           (__cdecl* assemblyForeach)(void(__cdecl* cb)(void*, void*), void* ud) = nullptr;
    void**         (__cdecl* domainGetAssemblies)(void* domain, size_t* size) = nullptr;
    void*          (__cdecl* assemblyGetImage)(void* assembly) = nullptr;
    const char*    (__cdecl* imageGetName)(void* image) = nullptr;
    void*          (__cdecl* classFromName)(void* image, const char* ns, const char* name) = nullptr;
    void*          (__cdecl* classGetNestedTypes)(void* cls, void** iter) = nullptr;
    const char*    (__cdecl* classGetName)(void* cls) = nullptr;
    void*          (__cdecl* classGetMethod)(void* cls, const char* name, int paramCount) = nullptr;
    void*          (__cdecl* classGetField)(void* cls, const char* name) = nullptr;
    uint32_t       (__cdecl* fieldGetOffset)(void* field) = nullptr;
    size_t         (__cdecl* il2cppFieldGetOffset)(void* field) = nullptr;
    void*          (__cdecl* classVtable)(void* domain, void* cls) = nullptr;
    void           (__cdecl* fieldStaticGetValue)(void* vtable, void* field, void* value) = nullptr;
    void           (__cdecl* il2cppFieldStaticGetValue)(void* field, void* value) = nullptr;
    void*          (__cdecl* objectGetClass)(void* obj) = nullptr;
    void*          (__cdecl* objectUnbox)(void* obj) = nullptr;
    uint8_t*       (__cdecl* arrayAddrWithSize)(void* arr, int32_t elemSize, uintptr_t idx) = nullptr;
    int32_t        (__cdecl* stringLength)(void* str) = nullptr;
    const wchar_t* (__cdecl* stringChars)(void* str) = nullptr;
    InvokeFn       runtimeInvoke = nullptr;

    /// Resolve a field offset by name on `cls`, returning true if found (non-zero).
    bool FieldOffset(void* cls, const char* name, uint32_t& outOffset) const;

    /// Find a nested class by exact name under `parentCls`.
    void* FindNestedClass(void* parentCls, const char* name) const;
};

using MonoApi = RuntimeApi;

constexpr uint32_t kMaxAssemblies = 4;

/// Callback invoked on an attached runtime thread once all requested assemblies are loaded.
/// `images[i]` corresponds to `spec.assemblies[i]`. Return true to atomically install `detour`.
using ResolveFn     = bool (*)(const RuntimeApi& api, void* domain, void* const* images);
using MonoResolveFn = ResolveFn;

struct HookSpec {
    Runtime     runtime                    = Runtime::Mono;
    const char* assemblies[kMaxAssemblies] = {};
    uint32_t    assemblyCount              = 0;
    ResolveFn   onResolve                  = nullptr;
    InvokeFn    detour                     = nullptr;
    InvokeFn*   outOrigInvoke              = nullptr;
    uint32_t    retryDelayMs               = 50;
    uint32_t    maxRetries                 = 600;
};

using MonoHookSpec = HookSpec;

/// Locate UnityPlayer.dll's global `mono_runtime_invoke` or `il2cpp_runtime_invoke` slot by
/// scanning `.text` for the `lea rdx, [rip+disp32]` xref to the symbol string in `.rdata`.
void* volatile* FindInvokeSlot(
    uint8_t* text, size_t textSz, uint8_t* rdata, size_t rdataSz, Runtime runtime = Runtime::Mono);
void* volatile* FindMonoInvokeSlot(
    uint8_t* text, size_t textSz, uint8_t* rdata, size_t rdataSz);

/// Locate UnityPlayer.dll's runtime invoke slot and spawn a background Win32 thread that waits
/// for Mono/IL2CPP, attaches to the root domain, resolves `spec.assemblies`, runs `spec.onResolve`,
/// and atomically swaps the slot to `spec.detour`.
bool InstallInvokeHook(const HookSpec& spec);
bool InstallInvokeHook(void* volatile* invokeSlot, const HookSpec& spec);
bool InstallMonoInvokeHook(const MonoHookSpec& spec);
bool InstallMonoInvokeHook(void* volatile* monoInvokeSlot, const MonoHookSpec& spec);

} // namespace mod::unity
