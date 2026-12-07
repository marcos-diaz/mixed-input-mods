#pragma once

#include <cstddef>
#include <cstdint>

namespace mod::hook {

/// Wildcard sentinel for `FindPatternMasked` (matches any byte).
constexpr int16_t kAny = -1;

/// Return true if the current host process executable filename matches `exeName` (case-insensitive).
bool IsHostExecutable(const wchar_t* exeName);

/// Locate PE section `sectionName` in `moduleName` (nullptr = host executable).
bool GetModuleSection(
    const wchar_t* moduleName, const char* sectionName, uint8_t** outStart, size_t* outSize);

/// Locate the `.text` section range of the host executable.
bool GetTextSection(uint8_t** outStart, size_t* outSize);

/// Locate the `.xcode` section of the host executable, falling back to `.text`.
bool GetCodeSection(uint8_t** outStart, size_t* outSize);

/// Return true if `[addr, addr + size)` lies within a committed, readable memory region.
bool IsReadableRegion(const void* addr, size_t size);

/// Scan `[start, start + size)` for exact byte pattern `pat` of length `patLen`.
uint8_t* FindPattern(uint8_t* start, size_t size, const uint8_t* pat, size_t patLen);

/// Scan `[start, start + size)` for exact byte pattern `pat`, skipping unreadable pages via `VirtualQuery`.
uint8_t* FindPatternSafe(uint8_t* start, size_t size, const uint8_t* pat, size_t patLen);

/// Scan `[start, start + size)` for a masked pattern (`0x00..0xFF` = exact byte, `kAny` = wildcard).
/// When `safe` is true, skips unreadable pages via `VirtualQuery`.
uint8_t* FindPatternMasked(
    uint8_t* start, size_t size, const int16_t* pat, size_t patLen, bool safe = false);

/// Resolve a 32-bit RIP-relative displacement at `dispAddr` (`dispAddr + 4 + *(int32_t*)dispAddr`).
uint8_t* ResolveRel32(const uint8_t* dispAddr);

template <typename T>
inline T ResolveRel32As(const uint8_t* dispAddr) {
    return reinterpret_cast<T>(ResolveRel32(dispAddr));
}

/// Write a 14-byte x64 absolute jump (`jmp qword ptr [rip+0]`) to `dest` at `dst`.
void WriteAbsJmp(uint8_t* dst, const void* dest);

/// Overwrite `patchLen` bytes (>= 14) at `target` with an absolute jump to `dest` (+ NOPs).
bool PatchAbsJmp(uint8_t* target, size_t patchLen, const void* dest);

/// Install an x64 absolute trampoline hook overwriting `patchLen` bytes (14..48) at `target`.
bool InstallInlineHook(uint8_t* target, size_t patchLen, void* detour, void** outTrampoline);

/// Atomically swap a pointer slot (vtable entry or global function pointer) if it equals `expected`.
bool PatchPointerSlot(void* volatile* slot, void* expected, void* replacement);

} // namespace mod::hook
