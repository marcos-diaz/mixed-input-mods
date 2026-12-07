// Reusable DirectInput8 controller discovery & left-stick (GUID_XAxis/GUID_YAxis) polling.
// Skips XInput devices via RawInput "IG_" VID/PID matching, normalizes axes with 0 deadzone
// (+Y = Up/Forward), and gates input on process window focus.

#include "../headers/gamepad.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define DIRECTINPUT_VERSION 0x0800

#include <windows.h>
#include <dinput.h>
#include <cmath>
#include <cstdint>
#include <cwchar>

namespace mod::directinput {
namespace {

constexpr DWORD kOptionalAnyAxis = DIDFT_OPTIONAL | DIDFT_ANYINSTANCE | DIDFT_AXIS;

DIOBJECTDATAFORMAT kObjFmt[2] = {
    { &GUID_XAxis, 0u, kOptionalAnyAxis, 0u },
    { &GUID_YAxis, 4u, kOptionalAnyAxis, 0u }
};

const DIDATAFORMAT kDataFmtXY = {
    sizeof(DIDATAFORMAT),
    sizeof(DIOBJECTDATAFORMAT),
    DIDF_ABSAXIS,
    8u,
    2u,
    kObjFmt
};

// Holds the active DirectInput8 controller interface and its axis range bounds.
// `dev` points to the acquired non-XInput joystick device, while `minX`/`maxX`
// and `minY`/`maxY` store the driver's reported physical range so raw signed
// integer readings can be normalized accurately into [-1.0f, 1.0f].
struct DiDevice {
    IDirectInputDevice8W* dev = nullptr;
    int32_t minX = -32767, maxX = 32767;
    int32_t minY = -32767, maxY = 32767;
};

using Di8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

IDirectInput8W* g_pDI = nullptr;
HWND            g_diHwnd = nullptr;
ULONGLONG       g_lastEnumTick = 0;
uint32_t        g_xinputIds[16] = {};
uint32_t        g_numXinput = 0;
DiDevice        g_device;

// Returns the currently focused window handle if it belongs to this process.
// Queries GetForegroundWindow and compares its owning PID against the current
// process ID, returning `nullptr` when the game is unfocused so controller
// polling is gated on focus and DirectInput receives a valid game HWND.
HWND GetProcessForegroundWindow() {
    HWND fg = GetForegroundWindow();
    if (!fg) return nullptr;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return (fgPid == GetCurrentProcessId()) ? fg : nullptr;
}

// Performs a case-insensitive substring check for "IG_" in a wide string.
// Windows appends "IG_" to the HID device path of XInput-compatible gamepads
// reported by RawInput, allowing us to identify XInput controllers without
// relying on WMI or hardcoded vendor/product tables.
bool ContainsIG(const wchar_t* s) {
    for (; s[0] && s[1] && s[2]; ++s) {
        if ((s[0] == L'I' || s[0] == L'i') &&
            (s[1] == L'G' || s[1] == L'g') &&
            s[2] == L'_') {
            return true;
        }
    }
    return false;
}

// Populates `g_xinputIds` with packed VID/PID pairs of attached XInput devices.
// Enumerates up to 64 RawInput HID devices, inspects each device's path for
// the "IG_" marker, and packs its 16-bit vendor and product IDs into a uint32
// matching DirectInput's `guidProduct.Data1` format for exclusion filtering.
void CollectXInputVidPids() {
    g_numXinput = 0;
    UINT num = 0;
    if (GetRawInputDeviceList(nullptr, &num, sizeof(RAWINPUTDEVICELIST)) != 0 || num == 0) return;
    if (num > 64) num = 64;

    RAWINPUTDEVICELIST list[64];
    if (GetRawInputDeviceList(list, &num, sizeof(RAWINPUTDEVICELIST)) == static_cast<UINT>(-1)) return;

    for (UINT i = 0; i < num && g_numXinput < 16; ++i) {
        if (list[i].dwType != RIM_TYPEHID) continue;

        wchar_t name[260] = {};
        UINT nChars = 260;
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICENAME, name, &nChars) == static_cast<UINT>(-1) ||
            !ContainsIG(name)) {
            continue;
        }

        RID_DEVICE_INFO info = {};
        info.cbSize = sizeof(info);
        UINT infoSz = sizeof(info);
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO, &info, &infoSz) != static_cast<UINT>(-1)) {
            g_xinputIds[g_numXinput++] =
                (info.hid.dwVendorId & 0xFFFFu) | ((info.hid.dwProductId & 0xFFFFu) << 16);
        }
    }
}

// DirectInput8 EnumDevices callback that selects the first non-XInput gamepad.
// Skips devices matching `g_xinputIds`, creates the device, sets the 2-axis XY
// format and background non-exclusive cooperative level (using `nullptr` or a
// private hidden window so System32\dinput8.dll never subclasses the game's main
// HWND WndProc), requests [-32767, 32767] range, acquires it, and stops enumeration.
BOOL CALLBACK EnumDevicesCb(LPCDIDEVICEINSTANCEW lpddi, LPVOID) {
    if (g_device.dev) return DIENUM_STOP;

    const uint32_t vidPid = lpddi->guidProduct.Data1;
    for (uint32_t i = 0; i < g_numXinput; ++i) {
        if (g_xinputIds[i] == vidPid) return DIENUM_CONTINUE;
    }

    IDirectInputDevice8W* pDev = nullptr;
    if (FAILED(g_pDI->CreateDevice(lpddi->guidInstance, &pDev, nullptr)) || !pDev) {
        return DIENUM_CONTINUE;
    }
    if (FAILED(pDev->SetDataFormat(&kDataFmtXY))) {
        pDev->Release();
        return DIENUM_CONTINUE;
    }
    if (FAILED(pDev->SetCooperativeLevel(nullptr, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE))) {
        if (!g_diHwnd) {
            g_diHwnd = CreateWindowExW(
                0, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0,
                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        }
        if (!g_diHwnd ||
            FAILED(pDev->SetCooperativeLevel(g_diHwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE))) {
            pDev->Release();
            return DIENUM_CONTINUE;
        }
    }

    DIPROPRANGE rng = {
        { sizeof(DIPROPRANGE), sizeof(DIPROPHEADER), 0u, DIPH_DEVICE }, -32767, 32767
    };
    pDev->SetProperty(DIPROP_RANGE, &rng.diph);

    DiDevice entry;
    entry.dev = pDev;

    DIPROPRANGE q = {
        { sizeof(DIPROPRANGE), sizeof(DIPROPHEADER), 0u, DIPH_BYOFFSET }, 0, 0
    };
    if (SUCCEEDED(pDev->GetProperty(DIPROP_RANGE, &q.diph)) && q.lMax > q.lMin) {
        entry.minX = q.lMin;
        entry.maxX = q.lMax;
    }
    q.diph.dwObj = 4u;
    if (SUCCEEDED(pDev->GetProperty(DIPROP_RANGE, &q.diph)) && q.lMax > q.lMin) {
        entry.minY = q.lMin;
        entry.maxY = q.lMax;
    }

    pDev->Acquire();
    g_device = entry;
    return DIENUM_STOP;
}

// Maps a raw DirectInput integer axis value from `[minV, maxV]` to `[-1.0f, 1.0f]`.
// Returns 0.0f if the range is invalid (`maxV <= minV`), linearly rescales the
// sample across the full span, and clamps the output to [-1.0f, 1.0f] to guard
// against out-of-range spikes from misbehaving HID drivers.
float NormalizeAxis(int32_t val, int32_t minV, int32_t maxV) {
    if (maxV <= minV) return 0.0f;
    float n = (static_cast<float>(val - minV) / static_cast<float>(maxV - minV)) * 2.0f - 1.0f;
    if (n < -1.0f) return -1.0f;
    if (n >  1.0f) return  1.0f;
    return n;
}

} // namespace

// Polls the first non-XInput DirectInput8 controller's left stick (X/Y axes).
// Ensures the game window is focused, lazily loads dinput8.dll and retries device
// discovery every 2s when detached, reads (lX, lY) with auto-reacquire on loss,
// normalizes to [-1.0f, 1.0f] (+Y = Up), and returns true on any non-zero deflection.
bool PollLeftStick(float& outX, float& outY) {
    outX = 0.0f;
    outY = 0.0f;

    if (!GetProcessForegroundWindow()) return false;

    if (!g_pDI) {
        HMODULE hDi = nullptr;
        wchar_t sysDir[MAX_PATH] = {};
        const UINT sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (sysLen > 0 && sysLen + 13 < MAX_PATH) {
            std::wcscat(sysDir, L"\\dinput8.dll");
            hDi = LoadLibraryW(sysDir);
        }
        if (!hDi) {
            hDi = LoadLibraryW(L"dinput8.dll");
        }
        if (!hDi) return false;
        auto pCreate = reinterpret_cast<Di8CreateFn>(
            reinterpret_cast<void*>(GetProcAddress(hDi, "DirectInput8Create")));
        if (!pCreate ||
            FAILED(pCreate(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W,
                           reinterpret_cast<void**>(&g_pDI), nullptr))) {
            g_pDI = nullptr;
            return false;
        }
    }

    const ULONGLONG now = GetTickCount64();
    if (!g_device.dev && (g_lastEnumTick == 0 || (now - g_lastEnumTick) >= 2000u)) {
        g_lastEnumTick = now;
        CollectXInputVidPids();
        g_pDI->EnumDevices(DI8DEVCLASS_GAMECTRL, EnumDevicesCb, nullptr, DIEDFL_ATTACHEDONLY);
    }

    if (!g_device.dev) return false;

    struct { int32_t lX; int32_t lY; } xy = {};
    g_device.dev->Poll();
    HRESULT hr = g_device.dev->GetDeviceState(sizeof(xy), &xy);
    if (FAILED(hr)) {
        g_device.dev->Acquire();
        g_device.dev->Poll();
        hr = g_device.dev->GetDeviceState(sizeof(xy), &xy);
        if (FAILED(hr)) return false;
    }

    const float fx = NormalizeAxis(xy.lX, g_device.minX, g_device.maxX);
    const float fy = -NormalizeAxis(xy.lY, g_device.minY, g_device.maxY);

    outX = fx;
    outY = fy;
    return (fx != 0.0f || fy != 0.0f);
}

bool PollLeftStickClamped(float& outX, float& outY) {
    if (!PollLeftStick(outX, outY)) return false;
    const float m2 = outX * outX + outY * outY;
    if (m2 > 1.0f) {
        const float inv = 1.0f / std::sqrt(m2);
        outX *= inv;
        outY *= inv;
    }
    return true;
}

} // namespace mod::directinput
