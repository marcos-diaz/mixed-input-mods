#pragma once

// Shared x86_64 forwarding proxy generator for System32 DLLs (dinput8, version, winmm).
// Usage in a proxy .cpp:
//   #define MY_EXPORTS(X) X(FuncA) X(FuncB)
//   MOD_DEFINE_DLL_PROXY(L"foo.dll", MY_EXPORTS)

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <cstddef>
#include <cwchar>

#define MOD_PROXY_NAME_ENTRY(name) #name,
#define MOD_PROXY_STUB_CALL(name)  "mod_proxy_stub " #name "\n"

// Generates the export-name table, thread-safe lazy System32 loader, and x64 forwarding stubs.
#define MOD_DEFINE_DLL_PROXY(dllNameLiteral, EXPORT_LIST)                               \
    namespace {                                                                         \
    /* Export names indexed in the same order as `g_realProxyProcs`. */                 \
    constexpr const char* kProxyExportNames[] = {                                       \
        EXPORT_LIST(MOD_PROXY_NAME_ENTRY)                                               \
    };                                                                                  \
    constexpr size_t kProxyExportCount =                                                \
        sizeof(kProxyExportNames) / sizeof(kProxyExportNames[0]);                       \
    /* One-time init state: 0 = uninitialized, 1 = loading, 2 = ready. */               \
    volatile LONG g_proxyInitState = 0;                                                 \
    } /* namespace */                                                                   \
                                                                                        \
    extern "C" {                                                                        \
    /* Cached function pointers resolved from the real System32 DLL. */                 \
    __attribute__((used)) void* g_realProxyProcs[kProxyExportCount] = {};               \
                                                                                        \
    /* Thread-safely loads `System32\<dll>` once on first forwarded call. */            \
    __attribute__((used)) void ModInitRealProxy(void) {                                 \
        /* Spin until either ready (2) or this thread wins the 0 -> 1 transition. */    \
        while (true) {                                                                  \
            if (g_proxyInitState == 2) return;                                          \
            if (InterlockedCompareExchange(&g_proxyInitState, 1, 0) == 0) break;        \
            YieldProcessor();                                                           \
        }                                                                               \
                                                                                        \
        /* Build `%SystemRoot%\System32\<dll>` and resolve every exported symbol. */    \
        constexpr wchar_t kSuffix[] = L"\\" dllNameLiteral;                             \
        wchar_t sysDir[MAX_PATH] = {};                                                  \
        const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);                         \
        if (len > 0 && len + (sizeof(kSuffix) / sizeof(wchar_t)) <= MAX_PATH) {         \
            std::wcscat(sysDir, kSuffix);                                               \
            if (HMODULE hReal = LoadLibraryW(sysDir)) {                                 \
                for (size_t i = 0; i < kProxyExportCount; ++i) {                        \
                    g_realProxyProcs[i] = reinterpret_cast<void*>(                      \
                        GetProcAddress(hReal, kProxyExportNames[i]));                   \
                }                                                                       \
            }                                                                           \
        }                                                                               \
                                                                                        \
        /* Publish initialized table to all waiting threads. */                         \
        InterlockedExchange(&g_proxyInitState, 2);                                      \
    }                                                                                   \
    } /* extern "C" */                                                                  \
                                                                                        \
    /* Emit one x64 tail-jump stub per export: fast-path jumps straight to cached */    \
    /* target; cold-path spills rcx/rdx/r8/r9, calls ModInitRealProxy, then jumps. */   \
    __asm__(                                                                            \
        ".text\n"                                                                       \
        ".set _proxy_idx, 0\n"                                                          \
        ".macro mod_proxy_stub sym\n"                                                   \
        ".globl \\sym\n"                                                                \
        ".def \\sym; .scl 2; .type 32; .endef\n"                                        \
        "\\sym:\n"                                                                      \
        "    movq g_realProxyProcs+(_proxy_idx*8)(%rip), %rax\n"                        \
        "    testq %rax, %rax\n"                                                        \
        "    jz 1f\n"                                                                   \
        "    jmp *%rax\n"                                                               \
        "1:\n"                                                                          \
        "    subq $0x28, %rsp\n"                                                        \
        "    movq %rcx, 0x30(%rsp)\n"                                                   \
        "    movq %rdx, 0x38(%rsp)\n"                                                   \
        "    movq %r8,  0x40(%rsp)\n"                                                   \
        "    movq %r9,  0x48(%rsp)\n"                                                   \
        "    call ModInitRealProxy\n"                                                   \
        "    movq 0x30(%rsp), %rcx\n"                                                   \
        "    movq 0x38(%rsp), %rdx\n"                                                   \
        "    movq 0x40(%rsp), %r8\n"                                                    \
        "    movq 0x48(%rsp), %r9\n"                                                    \
        "    addq $0x28, %rsp\n"                                                        \
        "    movq g_realProxyProcs+(_proxy_idx*8)(%rip), %rax\n"                        \
        "    testq %rax, %rax\n"                                                        \
        "    jz 2f\n"                                                                   \
        "    jmp *%rax\n"                                                               \
        "2:\n"                                                                          \
        "    xorl %eax, %eax\n"                                                         \
        "    ret\n"                                                                     \
        ".set _proxy_idx, _proxy_idx + 1\n"                                             \
        ".endm\n"                                                                       \
        EXPORT_LIST(MOD_PROXY_STUB_CALL)                                                \
        ".purgem mod_proxy_stub\n"                                                      \
    );
