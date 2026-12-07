// Reusable x64 PE section lookup, pattern scanning, RIP-relative resolution, and patching.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include "../headers/hook.h"

#include <windows.h>
#include <cstring>
#include <cwchar>

namespace mod::hook {
namespace {

template <typename ScanFn>
uint8_t* ScanSafeRegions(uint8_t* start, size_t size, size_t patLen, ScanFn&& scan) {
    if (!start || patLen == 0 || size < patLen) return nullptr;

    uint8_t* cur = start;
    uint8_t* end = start + size;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(cur, &mbi, sizeof(mbi)) == 0) break;

        uint8_t* regionEnd = static_cast<uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd > end) regionEnd = end;
        if (regionEnd <= cur) break;

        const bool readable =
            (mbi.State == MEM_COMMIT) && ((mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0);
        if (readable) {
            const size_t chunkSize = static_cast<size_t>(regionEnd - cur);
            if (chunkSize >= patLen) {
                if (uint8_t* hit = scan(cur, chunkSize)) {
                    return hit;
                }
            }
        }
        cur = regionEnd;
    }
    return nullptr;
}

uint8_t* FindPatternMaskedRaw(uint8_t* start, size_t size, const int16_t* pat, size_t patLen) {
    if (!start || !pat || patLen == 0 || size < patLen) return nullptr;

    for (size_t i = 0; i <= size - patLen; ++i) {
        bool match = true;
        for (size_t j = 0; j < patLen; ++j) {
            if (pat[j] >= 0 && start[i + j] != static_cast<uint8_t>(pat[j])) {
                match = false;
                break;
            }
        }
        if (match) return start + i;
    }
    return nullptr;
}

} // namespace

// Checks whether the current process executable matches `exeName`.
bool IsHostExecutable(const wchar_t* exeName) {
    if (!exeName) return false;

    wchar_t path[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;

    const wchar_t* slash = std::wcsrchr(path, L'\\');
    return _wcsicmp(slash ? slash + 1 : path, exeName) == 0;
}

// Locates PE section `sectionName` in `moduleName` (nullptr = main host process image).
bool GetModuleSection(
    const wchar_t* moduleName, const char* sectionName, uint8_t** outStart, size_t* outSize) {
    if (!sectionName || !outStart || !outSize) return false;
    const size_t len = std::strlen(sectionName);
    if (len == 0 || len > 8) return false;

    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(moduleName));
    if (!base) return false;

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(sec[i].Name, sectionName, len) == 0 &&
            (len == 8 || sec[i].Name[len] == '\0') &&
            sec[i].Misc.VirtualSize != 0) {
            *outStart = base + sec[i].VirtualAddress;
            *outSize  = sec[i].Misc.VirtualSize;
            return true;
        }
    }
    return false;
}

bool GetTextSection(uint8_t** outStart, size_t* outSize) {
    return GetModuleSection(nullptr, ".text", outStart, outSize);
}

bool GetCodeSection(uint8_t** outStart, size_t* outSize) {
    return GetModuleSection(nullptr, ".xcode", outStart, outSize) ||
           GetTextSection(outStart, outSize);
}

bool IsReadableRegion(const void* addr, size_t size) {
    if (!addr || size == 0) return false;

    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(addr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;

    const auto start     = reinterpret_cast<uintptr_t>(addr);
    const auto regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return size <= regionEnd - start;
}

uint8_t* FindPattern(uint8_t* start, size_t size, const uint8_t* pat, size_t patLen) {
    if (!start || !pat || patLen == 0 || size < patLen) return nullptr;

    for (size_t i = 0; i <= size - patLen; ++i) {
        if (std::memcmp(start + i, pat, patLen) == 0) return start + i;
    }
    return nullptr;
}

uint8_t* FindPatternSafe(uint8_t* start, size_t size, const uint8_t* pat, size_t patLen) {
    if (!pat) return nullptr;
    return ScanSafeRegions(start, size, patLen, [pat, patLen](uint8_t* cur, size_t chunkSize) {
        return FindPattern(cur, chunkSize, pat, patLen);
    });
}

uint8_t* FindPatternMasked(
    uint8_t* start, size_t size, const int16_t* pat, size_t patLen, bool safe) {
    if (!pat) return nullptr;
    if (!safe) {
        return FindPatternMaskedRaw(start, size, pat, patLen);
    }
    return ScanSafeRegions(start, size, patLen, [pat, patLen](uint8_t* cur, size_t chunkSize) {
        return FindPatternMaskedRaw(cur, chunkSize, pat, patLen);
    });
}

uint8_t* ResolveRel32(const uint8_t* dispAddr) {
    if (!dispAddr) return nullptr;
    int32_t disp = 0;
    std::memcpy(&disp, dispAddr, sizeof(disp));
    return const_cast<uint8_t*>(dispAddr) + 4 + disp;
}

void WriteAbsJmp(uint8_t* dst, const void* dest) {
    dst[0] = 0xFF;
    dst[1] = 0x25;
    std::memset(dst + 2, 0, 4);
    const uint64_t addr = reinterpret_cast<uint64_t>(dest);
    std::memcpy(dst + 6, &addr, sizeof(addr));
}

bool PatchAbsJmp(uint8_t* target, size_t patchLen, const void* dest) {
    if (!target || !dest || patchLen < 14) return false;

    DWORD oldProt = 0;
    if (!VirtualProtect(target, patchLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }

    WriteAbsJmp(target, dest);
    if (patchLen > 14) {
        std::memset(target + 14, 0x90, patchLen - 14);
    }

    DWORD unusedProt = 0;
    VirtualProtect(target, patchLen, oldProt, &unusedProt);
    FlushInstructionCache(GetCurrentProcess(), target, patchLen);
    return true;
}

bool InstallInlineHook(uint8_t* target, size_t patchLen, void* detour, void** outTrampoline) {
    if (!target || !detour || !outTrampoline || patchLen < 14 || patchLen > 48) return false;

    auto* tramp = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;

    std::memcpy(tramp, target, patchLen);
    WriteAbsJmp(tramp + patchLen, target + patchLen);
    FlushInstructionCache(GetCurrentProcess(), tramp, patchLen + 14);

    *outTrampoline = tramp;
    if (!PatchAbsJmp(target, patchLen, detour)) {
        *outTrampoline = nullptr;
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }
    return true;
}

bool PatchPointerSlot(void* volatile* slot, void* expected, void* replacement) {
    if (!slot) return false;

    void* addr = const_cast<void*>(static_cast<const volatile void*>(slot));
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(addr, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) {
        return false;
    }

    constexpr DWORD kWritableMask =
        PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY;
    const bool alreadyWritable = (mbi.Protect & kWritableMask) != 0;

    DWORD oldProt = 0;
    if (!alreadyWritable && !VirtualProtect(addr, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        return false;
    }

    void* prev = InterlockedCompareExchangePointer(slot, replacement, expected);

    if (!alreadyWritable) {
        DWORD unusedProt = 0;
        VirtualProtect(addr, sizeof(void*), oldProt, &unusedProt);
    }
    return prev == expected;
}

} // namespace mod::hook
