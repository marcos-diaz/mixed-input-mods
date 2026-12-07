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

struct WorkerState {
    void* volatile* slot = nullptr;
    MonoHookSpec    spec = {};
};

WorkerState g_worker{};

template <typename T>
T Proc(HMODULE mod, const char* name) {
    return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
}

bool LoadMonoApi(HMODULE hMono, MonoApi& api) {
    api.getRootDomain       = Proc<decltype(api.getRootDomain)>(hMono, "mono_get_root_domain");
    api.threadAttach        = Proc<decltype(api.threadAttach)>(hMono, "mono_thread_attach");
    api.threadDetach        = Proc<decltype(api.threadDetach)>(hMono, "mono_thread_detach");
    api.assemblyForeach     = Proc<decltype(api.assemblyForeach)>(hMono, "mono_assembly_foreach");
    api.assemblyGetImage    = Proc<decltype(api.assemblyGetImage)>(hMono, "mono_assembly_get_image");
    api.imageGetName        = Proc<decltype(api.imageGetName)>(hMono, "mono_image_get_name");
    api.classFromName       = Proc<decltype(api.classFromName)>(hMono, "mono_class_from_name");
    api.classGetNestedTypes = Proc<decltype(api.classGetNestedTypes)>(hMono, "mono_class_get_nested_types");
    api.classGetName        = Proc<decltype(api.classGetName)>(hMono, "mono_class_get_name");
    api.classGetMethod      = Proc<decltype(api.classGetMethod)>(hMono, "mono_class_get_method_from_name");
    api.classGetField       = Proc<decltype(api.classGetField)>(hMono, "mono_class_get_field_from_name");
    api.fieldGetOffset      = Proc<decltype(api.fieldGetOffset)>(hMono, "mono_field_get_offset");
    api.classVtable         = Proc<decltype(api.classVtable)>(hMono, "mono_class_vtable");
    api.fieldStaticGetValue = Proc<decltype(api.fieldStaticGetValue)>(hMono, "mono_field_static_get_value");
    api.objectGetClass      = Proc<decltype(api.objectGetClass)>(hMono, "mono_object_get_class");
    api.objectUnbox         = Proc<decltype(api.objectUnbox)>(hMono, "mono_object_unbox");
    api.arrayAddrWithSize   = Proc<decltype(api.arrayAddrWithSize)>(hMono, "mono_array_addr_with_size");
    api.stringLength        = Proc<decltype(api.stringLength)>(hMono, "mono_string_length");
    api.stringChars         = Proc<decltype(api.stringChars)>(hMono, "mono_string_chars");
    api.runtimeInvoke       = Proc<MonoInvokeFn>(hMono, "mono_runtime_invoke");

    return api.getRootDomain && api.threadAttach && api.threadDetach &&
           api.assemblyForeach && api.assemblyGetImage && api.imageGetName &&
           api.classFromName && api.classGetMethod && api.classGetField &&
           api.fieldGetOffset && api.runtimeInvoke;
}

struct AssemblySearch {
    const MonoApi*    api;
    const char* const* names;
    uint32_t          count;
    void*             images[kMaxAssemblies];
    uint32_t          found;
};

void __cdecl FindAssembliesCb(void* assembly, void* ud) {
    auto* ctx = static_cast<AssemblySearch*>(ud);
    if (!ctx || !assembly || ctx->found >= ctx->count) return;
    void* img = ctx->api->assemblyGetImage(assembly);
    if (!img) return;
    const char* name = ctx->api->imageGetName(img);
    if (!name) return;
    for (uint32_t i = 0; i < ctx->count; ++i) {
        if (!ctx->images[i] && ctx->names[i] && std::strcmp(name, ctx->names[i]) == 0) {
            ctx->images[i] = img;
            ++ctx->found;
        }
    }
}

DWORD WINAPI MonoWorkerThread(LPVOID) {
    const MonoHookSpec& spec = g_worker.spec;
    void* volatile* slot     = g_worker.slot;
    if (!slot || !spec.onResolve || !spec.detour || spec.assemblyCount == 0 ||
        spec.assemblyCount > kMaxAssemblies) {
        return 0;
    }

    HMODULE hMono = nullptr;
    for (uint32_t i = 0; i < spec.maxRetries && !hMono; ++i) {
        hMono = GetModuleHandleW(L"mono-2.0-bdwgc.dll");
        if (!hMono) Sleep(spec.retryDelayMs);
    }
    if (!hMono) return 0;

    MonoApi api{};
    if (!LoadMonoApi(hMono, api)) return 0;
    void* origInvoke = reinterpret_cast<void*>(api.runtimeInvoke);

    void* dom = nullptr;
    for (uint32_t i = 0; i < spec.maxRetries && (!dom || *slot != origInvoke); ++i) {
        dom = api.getRootDomain();
        if (!dom || *slot != origInvoke) Sleep(spec.retryDelayMs);
    }
    if (!dom || *slot != origInvoke) return 0;

    void* thread = api.threadAttach(dom);
    if (!thread) return 0;

    AssemblySearch ctx{ &api, spec.assemblies, spec.assemblyCount, {}, 0 };
    for (uint32_t i = 0; i < spec.maxRetries && ctx.found < ctx.count; ++i) {
        api.assemblyForeach(&FindAssembliesCb, &ctx);
        if (ctx.found < ctx.count) Sleep(spec.retryDelayMs);
    }

    bool ok = false;
    if (ctx.found == ctx.count) {
        ok = spec.onResolve(api, dom, ctx.images);
    }

    api.threadDetach(thread);

    if (ok) {
        if (spec.outOrigInvoke) *spec.outOrigInvoke = api.runtimeInvoke;
        hook::PatchPointerSlot(slot, origInvoke, reinterpret_cast<void*>(spec.detour));
    }
    return 0;
}

} // namespace

bool MonoApi::FieldOffset(void* cls, const char* name, uint32_t& outOffset) const {
    void* f = (cls && classGetField) ? classGetField(cls, name) : nullptr;
    outOffset = (f && fieldGetOffset) ? fieldGetOffset(f) : 0;
    return outOffset != 0;
}

void* MonoApi::FindNestedClass(void* parentCls, const char* name) const {
    if (!parentCls || !name || !classGetNestedTypes || !classGetName) return nullptr;
    void* iter = nullptr;
    while (void* nested = classGetNestedTypes(parentCls, &iter)) {
        const char* n = classGetName(nested);
        if (n && std::strcmp(n, name) == 0) return nested;
    }
    return nullptr;
}

void* volatile* FindMonoInvokeSlot(
    uint8_t* text, size_t textSz, uint8_t* rdata, size_t rdataSz) {
    static constexpr char kSym[] = "mono_runtime_invoke";
    uint8_t* str = hook::FindPattern(
        rdata, rdataSz, reinterpret_cast<const uint8_t*>(kSym), sizeof(kSym));
    if (!str || textSz < 19) return nullptr;

    uint8_t* textEnd = text + textSz;
    for (uint8_t* p = text; p + 19 <= textEnd; ++p) {
        if (p[0] != 0x48 || p[1] != 0x8D || p[2] != 0x15) continue;
        if (hook::ResolveRel32(p + 3) != str) continue;
        // Match `call rel32; mov [rip+disp32], rax`, allowing 0..8 bytes between `lea rdx`
        // and `call` (e.g. Unity 2018 emits `xor r8d, r8d` between them; Unity 6 emits it before).
        for (size_t gap = 0; gap <= 8 && p + 19 + gap <= textEnd; ++gap) {
            if (p[7 + gap] == 0xE8 &&
                p[12 + gap] == 0x48 && p[13 + gap] == 0x89 && p[14 + gap] == 0x05) {
                return hook::ResolveRel32As<void* volatile*>(p + 15 + gap);
            }
        }
    }
    return nullptr;
}

bool InstallMonoInvokeHook(void* volatile* monoInvokeSlot, const MonoHookSpec& spec) {
    if (!monoInvokeSlot || !spec.onResolve || !spec.detour) return false;
    g_worker.slot = monoInvokeSlot;
    g_worker.spec = spec;
    HANDLE thread = CreateThread(nullptr, 0, &MonoWorkerThread, nullptr, 0, nullptr);
    if (!thread) return false;
    CloseHandle(thread);
    return true;
}

bool InstallMonoInvokeHook(const MonoHookSpec& spec) {
    uint8_t *text = nullptr, *rdata = nullptr;
    size_t textSz = 0, rdataSz = 0;
    if (!hook::GetModuleSection(L"UnityPlayer.dll", ".text", &text, &textSz) ||
        !hook::GetModuleSection(L"UnityPlayer.dll", ".rdata", &rdata, &rdataSz)) {
        return false;
    }
    return InstallMonoInvokeHook(FindMonoInvokeSlot(text, textSz, rdata, rdataSz), spec);
}

} // namespace mod::unity
