// Transparent x86_64 forwarding stubs & lazy loader for all 17 Windows System32\version.dll exports.

#include "../headers/proxy.h"

#define VERSION_EXPORTS(X) \
    X(GetFileVersionInfoA) \
    X(GetFileVersionInfoByHandle) \
    X(GetFileVersionInfoExA) \
    X(GetFileVersionInfoExW) \
    X(GetFileVersionInfoSizeA) \
    X(GetFileVersionInfoSizeExA) \
    X(GetFileVersionInfoSizeExW) \
    X(GetFileVersionInfoSizeW) \
    X(GetFileVersionInfoW) \
    X(VerFindFileA) \
    X(VerFindFileW) \
    X(VerInstallFileA) \
    X(VerInstallFileW) \
    X(VerLanguageNameA) \
    X(VerLanguageNameW) \
    X(VerQueryValueA) \
    X(VerQueryValueW)

MOD_DEFINE_DLL_PROXY(L"version.dll", VERSION_EXPORTS)
