// Transparent x86_64 forwarding stubs & lazy loader for all 6 Windows System32\dinput8.dll exports.

#include "../headers/proxy.h"

#define DINPUT8_EXPORTS(X) \
    X(DirectInput8Create) \
    X(DllCanUnloadNow) \
    X(DllGetClassObject) \
    X(DllRegisterServer) \
    X(DllUnregisterServer) \
    X(GetdfDIJoystick)

MOD_DEFINE_DLL_PROXY(L"dinput8.dll", DINPUT8_EXPORTS)
