// Transparent x86_64 forwarding stubs & lazy loader for all 180 Windows System32\winmm.dll exports.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <cwchar>

#define WINMM_EXPORTS(X) \
    X(0,   CloseDriver) \
    X(1,   DefDriverProc) \
    X(2,   DriverCallback) \
    X(3,   DrvGetModuleHandle) \
    X(4,   GetDriverModuleHandle) \
    X(5,   OpenDriver) \
    X(6,   PlaySound) \
    X(7,   PlaySoundA) \
    X(8,   PlaySoundW) \
    X(9,   SendDriverMessage) \
    X(10,  WOWAppExit) \
    X(11,  auxGetDevCapsA) \
    X(12,  auxGetDevCapsW) \
    X(13,  auxGetNumDevs) \
    X(14,  auxGetVolume) \
    X(15,  auxOutMessage) \
    X(16,  auxSetVolume) \
    X(17,  joyConfigChanged) \
    X(18,  joyGetDevCapsA) \
    X(19,  joyGetDevCapsW) \
    X(20,  joyGetNumDevs) \
    X(21,  joyGetPos) \
    X(22,  joyGetPosEx) \
    X(23,  joyGetThreshold) \
    X(24,  joyReleaseCapture) \
    X(25,  joySetCapture) \
    X(26,  joySetThreshold) \
    X(27,  mciDriverNotify) \
    X(28,  mciDriverYield) \
    X(29,  mciExecute) \
    X(30,  mciFreeCommandResource) \
    X(31,  mciGetCreatorTask) \
    X(32,  mciGetDeviceIDA) \
    X(33,  mciGetDeviceIDFromElementIDA) \
    X(34,  mciGetDeviceIDFromElementIDW) \
    X(35,  mciGetDeviceIDW) \
    X(36,  mciGetDriverData) \
    X(37,  mciGetErrorStringA) \
    X(38,  mciGetErrorStringW) \
    X(39,  mciGetYieldProc) \
    X(40,  mciLoadCommandResource) \
    X(41,  mciSendCommandA) \
    X(42,  mciSendCommandW) \
    X(43,  mciSendStringA) \
    X(44,  mciSendStringW) \
    X(45,  mciSetDriverData) \
    X(46,  mciSetYieldProc) \
    X(47,  midiConnect) \
    X(48,  midiDisconnect) \
    X(49,  midiInAddBuffer) \
    X(50,  midiInClose) \
    X(51,  midiInGetDevCapsA) \
    X(52,  midiInGetDevCapsW) \
    X(53,  midiInGetErrorTextA) \
    X(54,  midiInGetErrorTextW) \
    X(55,  midiInGetID) \
    X(56,  midiInGetNumDevs) \
    X(57,  midiInMessage) \
    X(58,  midiInOpen) \
    X(59,  midiInPrepareHeader) \
    X(60,  midiInReset) \
    X(61,  midiInStart) \
    X(62,  midiInStop) \
    X(63,  midiInUnprepareHeader) \
    X(64,  midiOutCacheDrumPatches) \
    X(65,  midiOutCachePatches) \
    X(66,  midiOutClose) \
    X(67,  midiOutGetDevCapsA) \
    X(68,  midiOutGetDevCapsW) \
    X(69,  midiOutGetErrorTextA) \
    X(70,  midiOutGetErrorTextW) \
    X(71,  midiOutGetID) \
    X(72,  midiOutGetNumDevs) \
    X(73,  midiOutGetVolume) \
    X(74,  midiOutLongMsg) \
    X(75,  midiOutMessage) \
    X(76,  midiOutOpen) \
    X(77,  midiOutPrepareHeader) \
    X(78,  midiOutReset) \
    X(79,  midiOutSetVolume) \
    X(80,  midiOutShortMsg) \
    X(81,  midiOutUnprepareHeader) \
    X(82,  midiStreamClose) \
    X(83,  midiStreamOpen) \
    X(84,  midiStreamOut) \
    X(85,  midiStreamPause) \
    X(86,  midiStreamPosition) \
    X(87,  midiStreamProperty) \
    X(88,  midiStreamRestart) \
    X(89,  midiStreamStop) \
    X(90,  mixerClose) \
    X(91,  mixerGetControlDetailsA) \
    X(92,  mixerGetControlDetailsW) \
    X(93,  mixerGetDevCapsA) \
    X(94,  mixerGetDevCapsW) \
    X(95,  mixerGetID) \
    X(96,  mixerGetLineControlsA) \
    X(97,  mixerGetLineControlsW) \
    X(98,  mixerGetLineInfoA) \
    X(99,  mixerGetLineInfoW) \
    X(100, mixerGetNumDevs) \
    X(101, mixerMessage) \
    X(102, mixerOpen) \
    X(103, mixerSetControlDetails) \
    X(104, mmDrvInstall) \
    X(105, mmGetCurrentTask) \
    X(106, mmTaskBlock) \
    X(107, mmTaskCreate) \
    X(108, mmTaskSignal) \
    X(109, mmTaskYield) \
    X(110, mmioAdvance) \
    X(111, mmioAscend) \
    X(112, mmioClose) \
    X(113, mmioCreateChunk) \
    X(114, mmioDescend) \
    X(115, mmioFlush) \
    X(116, mmioGetInfo) \
    X(117, mmioInstallIOProcA) \
    X(118, mmioInstallIOProcW) \
    X(119, mmioOpenA) \
    X(120, mmioOpenW) \
    X(121, mmioRead) \
    X(122, mmioRenameA) \
    X(123, mmioRenameW) \
    X(124, mmioSeek) \
    X(125, mmioSendMessage) \
    X(126, mmioSetBuffer) \
    X(127, mmioSetInfo) \
    X(128, mmioStringToFOURCCA) \
    X(129, mmioStringToFOURCCW) \
    X(130, mmioWrite) \
    X(131, mmsystemGetVersion) \
    X(132, sndPlaySoundA) \
    X(133, sndPlaySoundW) \
    X(134, timeBeginPeriod) \
    X(135, timeEndPeriod) \
    X(136, timeGetDevCaps) \
    X(137, timeGetSystemTime) \
    X(138, timeGetTime) \
    X(139, timeKillEvent) \
    X(140, timeSetEvent) \
    X(141, waveInAddBuffer) \
    X(142, waveInClose) \
    X(143, waveInGetDevCapsA) \
    X(144, waveInGetDevCapsW) \
    X(145, waveInGetErrorTextA) \
    X(146, waveInGetErrorTextW) \
    X(147, waveInGetID) \
    X(148, waveInGetNumDevs) \
    X(149, waveInGetPosition) \
    X(150, waveInMessage) \
    X(151, waveInOpen) \
    X(152, waveInPrepareHeader) \
    X(153, waveInReset) \
    X(154, waveInStart) \
    X(155, waveInStop) \
    X(156, waveInUnprepareHeader) \
    X(157, waveOutBreakLoop) \
    X(158, waveOutClose) \
    X(159, waveOutGetDevCapsA) \
    X(160, waveOutGetDevCapsW) \
    X(161, waveOutGetErrorTextA) \
    X(162, waveOutGetErrorTextW) \
    X(163, waveOutGetID) \
    X(164, waveOutGetNumDevs) \
    X(165, waveOutGetPitch) \
    X(166, waveOutGetPlaybackRate) \
    X(167, waveOutGetPosition) \
    X(168, waveOutGetVolume) \
    X(169, waveOutMessage) \
    X(170, waveOutOpen) \
    X(171, waveOutPause) \
    X(172, waveOutPrepareHeader) \
    X(173, waveOutReset) \
    X(174, waveOutRestart) \
    X(175, waveOutSetPitch) \
    X(176, waveOutSetPlaybackRate) \
    X(177, waveOutSetVolume) \
    X(178, waveOutUnprepareHeader) \
    X(179, waveOutWrite)

namespace {

constexpr int kExportCount = 180;

#define WINMM_NAME_ENTRY(idx, name) #name,
constexpr const char* kExportNames[kExportCount] = {
    WINMM_EXPORTS(WINMM_NAME_ENTRY)
};
#undef WINMM_NAME_ENTRY

volatile LONG g_realInitState = 0; // 0 = uninit, 1 = initializing, 2 = ready

} // namespace

extern "C" {

void* g_realWinmmProcs[kExportCount] = {};

// Thread-safely loads the real Windows System32\winmm.dll once on first use.
void InitRealWinmm(void) {
    while (true) {
        if (g_realInitState == 2) return;
        if (InterlockedCompareExchange(&g_realInitState, 1, 0) == 0) break;
        YieldProcessor();
    }

    wchar_t sysDir[MAX_PATH] = {};
    const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len > 0 && len + 11 < MAX_PATH) {
        std::wcscat(sysDir, L"\\winmm.dll");
        HMODULE hReal = LoadLibraryW(sysDir);
        if (hReal) {
            for (int i = 0; i < kExportCount; ++i) {
                g_realWinmmProcs[i] = reinterpret_cast<void*>(GetProcAddress(hReal, kExportNames[i]));
            }
        }
    }

    InterlockedExchange(&g_realInitState, 2);
}

} // extern "C"

#define WINMM_PROXY_STUB(idx, name)                               \
    __asm__(                                                      \
        ".text\n"                                                 \
        ".globl " #name "\n"                                      \
        ".def " #name "; .scl 2; .type 32; .endef\n"              \
        #name ":\n"                                               \
        "    movq g_realWinmmProcs+(" #idx "*8)(%rip), %rax\n"    \
        "    testq %rax, %rax\n"                                  \
        "    jz 1f\n"                                             \
        "    jmp *%rax\n"                                         \
        "1:\n"                                                    \
        "    subq $0x28, %rsp\n"                                  \
        "    movq %rcx, 0x30(%rsp)\n"                             \
        "    movq %rdx, 0x38(%rsp)\n"                             \
        "    movq %r8,  0x40(%rsp)\n"                             \
        "    movq %r9,  0x48(%rsp)\n"                             \
        "    call InitRealWinmm\n"                                \
        "    movq 0x30(%rsp), %rcx\n"                             \
        "    movq 0x38(%rsp), %rdx\n"                             \
        "    movq 0x40(%rsp), %r8\n"                              \
        "    movq 0x48(%rsp), %r9\n"                              \
        "    addq $0x28, %rsp\n"                                  \
        "    movq g_realWinmmProcs+(" #idx "*8)(%rip), %rax\n"    \
        "    testq %rax, %rax\n"                                  \
        "    jz 2f\n"                                             \
        "    jmp *%rax\n"                                         \
        "2:\n"                                                    \
        "    xorl %eax, %eax\n"                                   \
        "    ret\n"                                               \
    );

WINMM_EXPORTS(WINMM_PROXY_STUB)
#undef WINMM_PROXY_STUB
