#include <windows.h>
#include "winmm_proxy.h"

extern "C" FARPROC g_winmmProcs[193] = {};

namespace {
HMODULE g_realWinmm = nullptr;

int __stdcall MissingStub() { return 0; }

struct ExportSpec {
    WORD ordinal;
    const char* name;
};

constexpr ExportSpec kSpecs[193] = {
    {4, "CloseDriver"},
    {5, "DefDriverProc"},
    {6, "DriverCallback"},
    {7, "DrvGetModuleHandle"},
    {8, "GetDriverModuleHandle"},
    {9, "NotifyCallbackData"},
    {10, "OpenDriver"},
    {11, "PlaySound"},
    {12, "PlaySoundA"},
    {13, "PlaySoundW"},
    {14, "SendDriverMessage"},
    {15, "WOW32DriverCallback"},
    {16, "WOW32ResolveMultiMediaHandle"},
    {17, "WOWAppExit"},
    {18, "aux32Message"},
    {19, "auxGetDevCapsA"},
    {20, "auxGetDevCapsW"},
    {21, "auxGetNumDevs"},
    {22, "auxGetVolume"},
    {23, "auxOutMessage"},
    {24, "auxSetVolume"},
    {25, "joy32Message"},
    {26, "joyConfigChanged"},
    {27, "joyGetDevCapsA"},
    {28, "joyGetDevCapsW"},
    {29, "joyGetNumDevs"},
    {30, "joyGetPos"},
    {31, "joyGetPosEx"},
    {32, "joyGetThreshold"},
    {33, "joyReleaseCapture"},
    {34, "joySetCapture"},
    {35, "joySetThreshold"},
    {36, "mci32Message"},
    {37, "mciDriverNotify"},
    {38, "mciDriverYield"},
    {3, "mciExecute"},
    {39, "mciFreeCommandResource"},
    {40, "mciGetCreatorTask"},
    {41, "mciGetDeviceIDA"},
    {42, "mciGetDeviceIDFromElementIDA"},
    {43, "mciGetDeviceIDFromElementIDW"},
    {44, "mciGetDeviceIDW"},
    {45, "mciGetDriverData"},
    {46, "mciGetErrorStringA"},
    {47, "mciGetErrorStringW"},
    {48, "mciGetYieldProc"},
    {49, "mciLoadCommandResource"},
    {50, "mciSendCommandA"},
    {51, "mciSendCommandW"},
    {52, "mciSendStringA"},
    {53, "mciSendStringW"},
    {54, "mciSetDriverData"},
    {55, "mciSetYieldProc"},
    {56, "mid32Message"},
    {57, "midiConnect"},
    {58, "midiDisconnect"},
    {59, "midiInAddBuffer"},
    {60, "midiInClose"},
    {61, "midiInGetDevCapsA"},
    {62, "midiInGetDevCapsW"},
    {63, "midiInGetErrorTextA"},
    {64, "midiInGetErrorTextW"},
    {65, "midiInGetID"},
    {66, "midiInGetNumDevs"},
    {67, "midiInMessage"},
    {68, "midiInOpen"},
    {69, "midiInPrepareHeader"},
    {70, "midiInReset"},
    {71, "midiInStart"},
    {72, "midiInStop"},
    {73, "midiInUnprepareHeader"},
    {74, "midiOutCacheDrumPatches"},
    {75, "midiOutCachePatches"},
    {76, "midiOutClose"},
    {77, "midiOutGetDevCapsA"},
    {78, "midiOutGetDevCapsW"},
    {79, "midiOutGetErrorTextA"},
    {80, "midiOutGetErrorTextW"},
    {81, "midiOutGetID"},
    {82, "midiOutGetNumDevs"},
    {83, "midiOutGetVolume"},
    {84, "midiOutLongMsg"},
    {85, "midiOutMessage"},
    {86, "midiOutOpen"},
    {87, "midiOutPrepareHeader"},
    {88, "midiOutReset"},
    {89, "midiOutSetVolume"},
    {90, "midiOutShortMsg"},
    {91, "midiOutUnprepareHeader"},
    {92, "midiStreamClose"},
    {93, "midiStreamOpen"},
    {94, "midiStreamOut"},
    {95, "midiStreamPause"},
    {96, "midiStreamPosition"},
    {97, "midiStreamProperty"},
    {98, "midiStreamRestart"},
    {99, "midiStreamStop"},
    {100, "mixerClose"},
    {101, "mixerGetControlDetailsA"},
    {102, "mixerGetControlDetailsW"},
    {103, "mixerGetDevCapsA"},
    {104, "mixerGetDevCapsW"},
    {105, "mixerGetID"},
    {106, "mixerGetLineControlsA"},
    {107, "mixerGetLineControlsW"},
    {108, "mixerGetLineInfoA"},
    {109, "mixerGetLineInfoW"},
    {110, "mixerGetNumDevs"},
    {111, "mixerMessage"},
    {112, "mixerOpen"},
    {113, "mixerSetControlDetails"},
    {114, "mmDrvInstall"},
    {115, "mmGetCurrentTask"},
    {116, "mmTaskBlock"},
    {117, "mmTaskCreate"},
    {118, "mmTaskSignal"},
    {119, "mmTaskYield"},
    {120, "mmioAdvance"},
    {121, "mmioAscend"},
    {122, "mmioClose"},
    {123, "mmioCreateChunk"},
    {124, "mmioDescend"},
    {125, "mmioFlush"},
    {126, "mmioGetInfo"},
    {127, "mmioInstallIOProcA"},
    {128, "mmioInstallIOProcW"},
    {129, "mmioOpenA"},
    {130, "mmioOpenW"},
    {131, "mmioRead"},
    {132, "mmioRenameA"},
    {133, "mmioRenameW"},
    {134, "mmioSeek"},
    {135, "mmioSendMessage"},
    {136, "mmioSetBuffer"},
    {137, "mmioSetInfo"},
    {138, "mmioStringToFOURCCA"},
    {139, "mmioStringToFOURCCW"},
    {140, "mmioWrite"},
    {141, "mmsystemGetVersion"},
    {142, "mod32Message"},
    {143, "mxd32Message"},
    {144, "sndPlaySoundA"},
    {145, "sndPlaySoundW"},
    {146, "tid32Message"},
    {147, "timeBeginPeriod"},
    {148, "timeEndPeriod"},
    {149, "timeGetDevCaps"},
    {150, "timeGetSystemTime"},
    {151, "timeGetTime"},
    {152, "timeKillEvent"},
    {153, "timeSetEvent"},
    {154, "waveInAddBuffer"},
    {155, "waveInClose"},
    {156, "waveInGetDevCapsA"},
    {157, "waveInGetDevCapsW"},
    {158, "waveInGetErrorTextA"},
    {159, "waveInGetErrorTextW"},
    {160, "waveInGetID"},
    {161, "waveInGetNumDevs"},
    {162, "waveInGetPosition"},
    {163, "waveInMessage"},
    {164, "waveInOpen"},
    {165, "waveInPrepareHeader"},
    {166, "waveInReset"},
    {167, "waveInStart"},
    {168, "waveInStop"},
    {169, "waveInUnprepareHeader"},
    {170, "waveOutBreakLoop"},
    {171, "waveOutClose"},
    {172, "waveOutGetDevCapsA"},
    {173, "waveOutGetDevCapsW"},
    {174, "waveOutGetErrorTextA"},
    {175, "waveOutGetErrorTextW"},
    {176, "waveOutGetID"},
    {177, "waveOutGetNumDevs"},
    {178, "waveOutGetPitch"},
    {179, "waveOutGetPlaybackRate"},
    {180, "waveOutGetPosition"},
    {181, "waveOutGetVolume"},
    {182, "waveOutMessage"},
    {183, "waveOutOpen"},
    {184, "waveOutPause"},
    {185, "waveOutPrepareHeader"},
    {186, "waveOutReset"},
    {187, "waveOutRestart"},
    {188, "waveOutSetPitch"},
    {189, "waveOutSetPlaybackRate"},
    {190, "waveOutSetVolume"},
    {191, "waveOutUnprepareHeader"},
    {192, "waveOutWrite"},
    {193, "wid32Message"},
    {194, "wod32Message"},
    {2, nullptr},
};
} // namespace

bool InitWinmmProxy() {
    if (g_realWinmm) return true;
    wchar_t sysDir[MAX_PATH] = {};
    UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 12) return false;
    lstrcatW(sysDir, L"\\winmm.dll");
    g_realWinmm = LoadLibraryW(sysDir);
    if (!g_realWinmm) return false;
    for (size_t i = 0; i < 193; ++i) {
        FARPROC fn = nullptr;
        if (kSpecs[i].name) {
            fn = GetProcAddress(g_realWinmm, kSpecs[i].name);
        }
        if (!fn) {
            fn = GetProcAddress(g_realWinmm, MAKEINTRESOURCEA(kSpecs[i].ordinal));
        }
        g_winmmProcs[i] = fn ? fn : reinterpret_cast<FARPROC>(&MissingStub);
    }
    // Enable 1 ms Windows timer resolution so the network thread's 4 ms poll & 14 ms (70 Hz)
    // send interval aren't quantized to 15.625 ms / 31.25 ms (32 Hz).
    using fn_timePeriod_t = UINT(WINAPI*)(UINT);
    if (auto pBegin = reinterpret_cast<fn_timePeriod_t>(GetProcAddress(g_realWinmm, "timeBeginPeriod"))) {
        pBegin(1);
    }
    return true;
}

void ShutdownWinmmProxy() {
    if (g_realWinmm) {
        using fn_timePeriod_t = UINT(WINAPI*)(UINT);
        if (auto pEnd = reinterpret_cast<fn_timePeriod_t>(GetProcAddress(g_realWinmm, "timeEndPeriod"))) {
            pEnd(1);
        }
        FreeLibrary(g_realWinmm);
        g_realWinmm = nullptr;
    }
}

extern "C" {
__declspec(naked) void __cdecl ProxyWinmm_0() {
    __asm { jmp dword ptr [g_winmmProcs + 0] }
}
__declspec(naked) void __cdecl ProxyWinmm_1() {
    __asm { jmp dword ptr [g_winmmProcs + 4] }
}
__declspec(naked) void __cdecl ProxyWinmm_2() {
    __asm { jmp dword ptr [g_winmmProcs + 8] }
}
__declspec(naked) void __cdecl ProxyWinmm_3() {
    __asm { jmp dword ptr [g_winmmProcs + 12] }
}
__declspec(naked) void __cdecl ProxyWinmm_4() {
    __asm { jmp dword ptr [g_winmmProcs + 16] }
}
__declspec(naked) void __cdecl ProxyWinmm_5() {
    __asm { jmp dword ptr [g_winmmProcs + 20] }
}
__declspec(naked) void __cdecl ProxyWinmm_6() {
    __asm { jmp dword ptr [g_winmmProcs + 24] }
}
__declspec(naked) void __cdecl ProxyWinmm_7() {
    __asm { jmp dword ptr [g_winmmProcs + 28] }
}
__declspec(naked) void __cdecl ProxyWinmm_8() {
    __asm { jmp dword ptr [g_winmmProcs + 32] }
}
__declspec(naked) void __cdecl ProxyWinmm_9() {
    __asm { jmp dword ptr [g_winmmProcs + 36] }
}
__declspec(naked) void __cdecl ProxyWinmm_10() {
    __asm { jmp dword ptr [g_winmmProcs + 40] }
}
__declspec(naked) void __cdecl ProxyWinmm_11() {
    __asm { jmp dword ptr [g_winmmProcs + 44] }
}
__declspec(naked) void __cdecl ProxyWinmm_12() {
    __asm { jmp dword ptr [g_winmmProcs + 48] }
}
__declspec(naked) void __cdecl ProxyWinmm_13() {
    __asm { jmp dword ptr [g_winmmProcs + 52] }
}
__declspec(naked) void __cdecl ProxyWinmm_14() {
    __asm { jmp dword ptr [g_winmmProcs + 56] }
}
__declspec(naked) void __cdecl ProxyWinmm_15() {
    __asm { jmp dword ptr [g_winmmProcs + 60] }
}
__declspec(naked) void __cdecl ProxyWinmm_16() {
    __asm { jmp dword ptr [g_winmmProcs + 64] }
}
__declspec(naked) void __cdecl ProxyWinmm_17() {
    __asm { jmp dword ptr [g_winmmProcs + 68] }
}
__declspec(naked) void __cdecl ProxyWinmm_18() {
    __asm { jmp dword ptr [g_winmmProcs + 72] }
}
__declspec(naked) void __cdecl ProxyWinmm_19() {
    __asm { jmp dword ptr [g_winmmProcs + 76] }
}
__declspec(naked) void __cdecl ProxyWinmm_20() {
    __asm { jmp dword ptr [g_winmmProcs + 80] }
}
__declspec(naked) void __cdecl ProxyWinmm_21() {
    __asm { jmp dword ptr [g_winmmProcs + 84] }
}
__declspec(naked) void __cdecl ProxyWinmm_22() {
    __asm { jmp dword ptr [g_winmmProcs + 88] }
}
__declspec(naked) void __cdecl ProxyWinmm_23() {
    __asm { jmp dword ptr [g_winmmProcs + 92] }
}
__declspec(naked) void __cdecl ProxyWinmm_24() {
    __asm { jmp dword ptr [g_winmmProcs + 96] }
}
__declspec(naked) void __cdecl ProxyWinmm_25() {
    __asm { jmp dword ptr [g_winmmProcs + 100] }
}
__declspec(naked) void __cdecl ProxyWinmm_26() {
    __asm { jmp dword ptr [g_winmmProcs + 104] }
}
__declspec(naked) void __cdecl ProxyWinmm_27() {
    __asm { jmp dword ptr [g_winmmProcs + 108] }
}
__declspec(naked) void __cdecl ProxyWinmm_28() {
    __asm { jmp dword ptr [g_winmmProcs + 112] }
}
__declspec(naked) void __cdecl ProxyWinmm_29() {
    __asm { jmp dword ptr [g_winmmProcs + 116] }
}
__declspec(naked) void __cdecl ProxyWinmm_30() {
    __asm { jmp dword ptr [g_winmmProcs + 120] }
}
__declspec(naked) void __cdecl ProxyWinmm_31() {
    __asm { jmp dword ptr [g_winmmProcs + 124] }
}
__declspec(naked) void __cdecl ProxyWinmm_32() {
    __asm { jmp dword ptr [g_winmmProcs + 128] }
}
__declspec(naked) void __cdecl ProxyWinmm_33() {
    __asm { jmp dword ptr [g_winmmProcs + 132] }
}
__declspec(naked) void __cdecl ProxyWinmm_34() {
    __asm { jmp dword ptr [g_winmmProcs + 136] }
}
__declspec(naked) void __cdecl ProxyWinmm_35() {
    __asm { jmp dword ptr [g_winmmProcs + 140] }
}
__declspec(naked) void __cdecl ProxyWinmm_36() {
    __asm { jmp dword ptr [g_winmmProcs + 144] }
}
__declspec(naked) void __cdecl ProxyWinmm_37() {
    __asm { jmp dword ptr [g_winmmProcs + 148] }
}
__declspec(naked) void __cdecl ProxyWinmm_38() {
    __asm { jmp dword ptr [g_winmmProcs + 152] }
}
__declspec(naked) void __cdecl ProxyWinmm_39() {
    __asm { jmp dword ptr [g_winmmProcs + 156] }
}
__declspec(naked) void __cdecl ProxyWinmm_40() {
    __asm { jmp dword ptr [g_winmmProcs + 160] }
}
__declspec(naked) void __cdecl ProxyWinmm_41() {
    __asm { jmp dword ptr [g_winmmProcs + 164] }
}
__declspec(naked) void __cdecl ProxyWinmm_42() {
    __asm { jmp dword ptr [g_winmmProcs + 168] }
}
__declspec(naked) void __cdecl ProxyWinmm_43() {
    __asm { jmp dword ptr [g_winmmProcs + 172] }
}
__declspec(naked) void __cdecl ProxyWinmm_44() {
    __asm { jmp dword ptr [g_winmmProcs + 176] }
}
__declspec(naked) void __cdecl ProxyWinmm_45() {
    __asm { jmp dword ptr [g_winmmProcs + 180] }
}
__declspec(naked) void __cdecl ProxyWinmm_46() {
    __asm { jmp dword ptr [g_winmmProcs + 184] }
}
__declspec(naked) void __cdecl ProxyWinmm_47() {
    __asm { jmp dword ptr [g_winmmProcs + 188] }
}
__declspec(naked) void __cdecl ProxyWinmm_48() {
    __asm { jmp dword ptr [g_winmmProcs + 192] }
}
__declspec(naked) void __cdecl ProxyWinmm_49() {
    __asm { jmp dword ptr [g_winmmProcs + 196] }
}
__declspec(naked) void __cdecl ProxyWinmm_50() {
    __asm { jmp dword ptr [g_winmmProcs + 200] }
}
__declspec(naked) void __cdecl ProxyWinmm_51() {
    __asm { jmp dword ptr [g_winmmProcs + 204] }
}
__declspec(naked) void __cdecl ProxyWinmm_52() {
    __asm { jmp dword ptr [g_winmmProcs + 208] }
}
__declspec(naked) void __cdecl ProxyWinmm_53() {
    __asm { jmp dword ptr [g_winmmProcs + 212] }
}
__declspec(naked) void __cdecl ProxyWinmm_54() {
    __asm { jmp dword ptr [g_winmmProcs + 216] }
}
__declspec(naked) void __cdecl ProxyWinmm_55() {
    __asm { jmp dword ptr [g_winmmProcs + 220] }
}
__declspec(naked) void __cdecl ProxyWinmm_56() {
    __asm { jmp dword ptr [g_winmmProcs + 224] }
}
__declspec(naked) void __cdecl ProxyWinmm_57() {
    __asm { jmp dword ptr [g_winmmProcs + 228] }
}
__declspec(naked) void __cdecl ProxyWinmm_58() {
    __asm { jmp dword ptr [g_winmmProcs + 232] }
}
__declspec(naked) void __cdecl ProxyWinmm_59() {
    __asm { jmp dword ptr [g_winmmProcs + 236] }
}
__declspec(naked) void __cdecl ProxyWinmm_60() {
    __asm { jmp dword ptr [g_winmmProcs + 240] }
}
__declspec(naked) void __cdecl ProxyWinmm_61() {
    __asm { jmp dword ptr [g_winmmProcs + 244] }
}
__declspec(naked) void __cdecl ProxyWinmm_62() {
    __asm { jmp dword ptr [g_winmmProcs + 248] }
}
__declspec(naked) void __cdecl ProxyWinmm_63() {
    __asm { jmp dword ptr [g_winmmProcs + 252] }
}
__declspec(naked) void __cdecl ProxyWinmm_64() {
    __asm { jmp dword ptr [g_winmmProcs + 256] }
}
__declspec(naked) void __cdecl ProxyWinmm_65() {
    __asm { jmp dword ptr [g_winmmProcs + 260] }
}
__declspec(naked) void __cdecl ProxyWinmm_66() {
    __asm { jmp dword ptr [g_winmmProcs + 264] }
}
__declspec(naked) void __cdecl ProxyWinmm_67() {
    __asm { jmp dword ptr [g_winmmProcs + 268] }
}
__declspec(naked) void __cdecl ProxyWinmm_68() {
    __asm { jmp dword ptr [g_winmmProcs + 272] }
}
__declspec(naked) void __cdecl ProxyWinmm_69() {
    __asm { jmp dword ptr [g_winmmProcs + 276] }
}
__declspec(naked) void __cdecl ProxyWinmm_70() {
    __asm { jmp dword ptr [g_winmmProcs + 280] }
}
__declspec(naked) void __cdecl ProxyWinmm_71() {
    __asm { jmp dword ptr [g_winmmProcs + 284] }
}
__declspec(naked) void __cdecl ProxyWinmm_72() {
    __asm { jmp dword ptr [g_winmmProcs + 288] }
}
__declspec(naked) void __cdecl ProxyWinmm_73() {
    __asm { jmp dword ptr [g_winmmProcs + 292] }
}
__declspec(naked) void __cdecl ProxyWinmm_74() {
    __asm { jmp dword ptr [g_winmmProcs + 296] }
}
__declspec(naked) void __cdecl ProxyWinmm_75() {
    __asm { jmp dword ptr [g_winmmProcs + 300] }
}
__declspec(naked) void __cdecl ProxyWinmm_76() {
    __asm { jmp dword ptr [g_winmmProcs + 304] }
}
__declspec(naked) void __cdecl ProxyWinmm_77() {
    __asm { jmp dword ptr [g_winmmProcs + 308] }
}
__declspec(naked) void __cdecl ProxyWinmm_78() {
    __asm { jmp dword ptr [g_winmmProcs + 312] }
}
__declspec(naked) void __cdecl ProxyWinmm_79() {
    __asm { jmp dword ptr [g_winmmProcs + 316] }
}
__declspec(naked) void __cdecl ProxyWinmm_80() {
    __asm { jmp dword ptr [g_winmmProcs + 320] }
}
__declspec(naked) void __cdecl ProxyWinmm_81() {
    __asm { jmp dword ptr [g_winmmProcs + 324] }
}
__declspec(naked) void __cdecl ProxyWinmm_82() {
    __asm { jmp dword ptr [g_winmmProcs + 328] }
}
__declspec(naked) void __cdecl ProxyWinmm_83() {
    __asm { jmp dword ptr [g_winmmProcs + 332] }
}
__declspec(naked) void __cdecl ProxyWinmm_84() {
    __asm { jmp dword ptr [g_winmmProcs + 336] }
}
__declspec(naked) void __cdecl ProxyWinmm_85() {
    __asm { jmp dword ptr [g_winmmProcs + 340] }
}
__declspec(naked) void __cdecl ProxyWinmm_86() {
    __asm { jmp dword ptr [g_winmmProcs + 344] }
}
__declspec(naked) void __cdecl ProxyWinmm_87() {
    __asm { jmp dword ptr [g_winmmProcs + 348] }
}
__declspec(naked) void __cdecl ProxyWinmm_88() {
    __asm { jmp dword ptr [g_winmmProcs + 352] }
}
__declspec(naked) void __cdecl ProxyWinmm_89() {
    __asm { jmp dword ptr [g_winmmProcs + 356] }
}
__declspec(naked) void __cdecl ProxyWinmm_90() {
    __asm { jmp dword ptr [g_winmmProcs + 360] }
}
__declspec(naked) void __cdecl ProxyWinmm_91() {
    __asm { jmp dword ptr [g_winmmProcs + 364] }
}
__declspec(naked) void __cdecl ProxyWinmm_92() {
    __asm { jmp dword ptr [g_winmmProcs + 368] }
}
__declspec(naked) void __cdecl ProxyWinmm_93() {
    __asm { jmp dword ptr [g_winmmProcs + 372] }
}
__declspec(naked) void __cdecl ProxyWinmm_94() {
    __asm { jmp dword ptr [g_winmmProcs + 376] }
}
__declspec(naked) void __cdecl ProxyWinmm_95() {
    __asm { jmp dword ptr [g_winmmProcs + 380] }
}
__declspec(naked) void __cdecl ProxyWinmm_96() {
    __asm { jmp dword ptr [g_winmmProcs + 384] }
}
__declspec(naked) void __cdecl ProxyWinmm_97() {
    __asm { jmp dword ptr [g_winmmProcs + 388] }
}
__declspec(naked) void __cdecl ProxyWinmm_98() {
    __asm { jmp dword ptr [g_winmmProcs + 392] }
}
__declspec(naked) void __cdecl ProxyWinmm_99() {
    __asm { jmp dword ptr [g_winmmProcs + 396] }
}
__declspec(naked) void __cdecl ProxyWinmm_100() {
    __asm { jmp dword ptr [g_winmmProcs + 400] }
}
__declspec(naked) void __cdecl ProxyWinmm_101() {
    __asm { jmp dword ptr [g_winmmProcs + 404] }
}
__declspec(naked) void __cdecl ProxyWinmm_102() {
    __asm { jmp dword ptr [g_winmmProcs + 408] }
}
__declspec(naked) void __cdecl ProxyWinmm_103() {
    __asm { jmp dword ptr [g_winmmProcs + 412] }
}
__declspec(naked) void __cdecl ProxyWinmm_104() {
    __asm { jmp dword ptr [g_winmmProcs + 416] }
}
__declspec(naked) void __cdecl ProxyWinmm_105() {
    __asm { jmp dword ptr [g_winmmProcs + 420] }
}
__declspec(naked) void __cdecl ProxyWinmm_106() {
    __asm { jmp dword ptr [g_winmmProcs + 424] }
}
__declspec(naked) void __cdecl ProxyWinmm_107() {
    __asm { jmp dword ptr [g_winmmProcs + 428] }
}
__declspec(naked) void __cdecl ProxyWinmm_108() {
    __asm { jmp dword ptr [g_winmmProcs + 432] }
}
__declspec(naked) void __cdecl ProxyWinmm_109() {
    __asm { jmp dword ptr [g_winmmProcs + 436] }
}
__declspec(naked) void __cdecl ProxyWinmm_110() {
    __asm { jmp dword ptr [g_winmmProcs + 440] }
}
__declspec(naked) void __cdecl ProxyWinmm_111() {
    __asm { jmp dword ptr [g_winmmProcs + 444] }
}
__declspec(naked) void __cdecl ProxyWinmm_112() {
    __asm { jmp dword ptr [g_winmmProcs + 448] }
}
__declspec(naked) void __cdecl ProxyWinmm_113() {
    __asm { jmp dword ptr [g_winmmProcs + 452] }
}
__declspec(naked) void __cdecl ProxyWinmm_114() {
    __asm { jmp dword ptr [g_winmmProcs + 456] }
}
__declspec(naked) void __cdecl ProxyWinmm_115() {
    __asm { jmp dword ptr [g_winmmProcs + 460] }
}
__declspec(naked) void __cdecl ProxyWinmm_116() {
    __asm { jmp dword ptr [g_winmmProcs + 464] }
}
__declspec(naked) void __cdecl ProxyWinmm_117() {
    __asm { jmp dword ptr [g_winmmProcs + 468] }
}
__declspec(naked) void __cdecl ProxyWinmm_118() {
    __asm { jmp dword ptr [g_winmmProcs + 472] }
}
__declspec(naked) void __cdecl ProxyWinmm_119() {
    __asm { jmp dword ptr [g_winmmProcs + 476] }
}
__declspec(naked) void __cdecl ProxyWinmm_120() {
    __asm { jmp dword ptr [g_winmmProcs + 480] }
}
__declspec(naked) void __cdecl ProxyWinmm_121() {
    __asm { jmp dword ptr [g_winmmProcs + 484] }
}
__declspec(naked) void __cdecl ProxyWinmm_122() {
    __asm { jmp dword ptr [g_winmmProcs + 488] }
}
__declspec(naked) void __cdecl ProxyWinmm_123() {
    __asm { jmp dword ptr [g_winmmProcs + 492] }
}
__declspec(naked) void __cdecl ProxyWinmm_124() {
    __asm { jmp dword ptr [g_winmmProcs + 496] }
}
__declspec(naked) void __cdecl ProxyWinmm_125() {
    __asm { jmp dword ptr [g_winmmProcs + 500] }
}
__declspec(naked) void __cdecl ProxyWinmm_126() {
    __asm { jmp dword ptr [g_winmmProcs + 504] }
}
__declspec(naked) void __cdecl ProxyWinmm_127() {
    __asm { jmp dword ptr [g_winmmProcs + 508] }
}
__declspec(naked) void __cdecl ProxyWinmm_128() {
    __asm { jmp dword ptr [g_winmmProcs + 512] }
}
__declspec(naked) void __cdecl ProxyWinmm_129() {
    __asm { jmp dword ptr [g_winmmProcs + 516] }
}
__declspec(naked) void __cdecl ProxyWinmm_130() {
    __asm { jmp dword ptr [g_winmmProcs + 520] }
}
__declspec(naked) void __cdecl ProxyWinmm_131() {
    __asm { jmp dword ptr [g_winmmProcs + 524] }
}
__declspec(naked) void __cdecl ProxyWinmm_132() {
    __asm { jmp dword ptr [g_winmmProcs + 528] }
}
__declspec(naked) void __cdecl ProxyWinmm_133() {
    __asm { jmp dword ptr [g_winmmProcs + 532] }
}
__declspec(naked) void __cdecl ProxyWinmm_134() {
    __asm { jmp dword ptr [g_winmmProcs + 536] }
}
__declspec(naked) void __cdecl ProxyWinmm_135() {
    __asm { jmp dword ptr [g_winmmProcs + 540] }
}
__declspec(naked) void __cdecl ProxyWinmm_136() {
    __asm { jmp dword ptr [g_winmmProcs + 544] }
}
__declspec(naked) void __cdecl ProxyWinmm_137() {
    __asm { jmp dword ptr [g_winmmProcs + 548] }
}
__declspec(naked) void __cdecl ProxyWinmm_138() {
    __asm { jmp dword ptr [g_winmmProcs + 552] }
}
__declspec(naked) void __cdecl ProxyWinmm_139() {
    __asm { jmp dword ptr [g_winmmProcs + 556] }
}
__declspec(naked) void __cdecl ProxyWinmm_140() {
    __asm { jmp dword ptr [g_winmmProcs + 560] }
}
__declspec(naked) void __cdecl ProxyWinmm_141() {
    __asm { jmp dword ptr [g_winmmProcs + 564] }
}
__declspec(naked) void __cdecl ProxyWinmm_142() {
    __asm { jmp dword ptr [g_winmmProcs + 568] }
}
__declspec(naked) void __cdecl ProxyWinmm_143() {
    __asm { jmp dword ptr [g_winmmProcs + 572] }
}
__declspec(naked) void __cdecl ProxyWinmm_144() {
    __asm { jmp dword ptr [g_winmmProcs + 576] }
}
__declspec(naked) void __cdecl ProxyWinmm_145() {
    __asm { jmp dword ptr [g_winmmProcs + 580] }
}
__declspec(naked) void __cdecl ProxyWinmm_146() {
    __asm { jmp dword ptr [g_winmmProcs + 584] }
}
__declspec(naked) void __cdecl ProxyWinmm_147() {
    __asm { jmp dword ptr [g_winmmProcs + 588] }
}
__declspec(naked) void __cdecl ProxyWinmm_148() {
    __asm { jmp dword ptr [g_winmmProcs + 592] }
}
__declspec(naked) void __cdecl ProxyWinmm_149() {
    __asm { jmp dword ptr [g_winmmProcs + 596] }
}
__declspec(naked) void __cdecl ProxyWinmm_150() {
    __asm { jmp dword ptr [g_winmmProcs + 600] }
}
__declspec(naked) void __cdecl ProxyWinmm_151() {
    __asm { jmp dword ptr [g_winmmProcs + 604] }
}
__declspec(naked) void __cdecl ProxyWinmm_152() {
    __asm { jmp dword ptr [g_winmmProcs + 608] }
}
__declspec(naked) void __cdecl ProxyWinmm_153() {
    __asm { jmp dword ptr [g_winmmProcs + 612] }
}
__declspec(naked) void __cdecl ProxyWinmm_154() {
    __asm { jmp dword ptr [g_winmmProcs + 616] }
}
__declspec(naked) void __cdecl ProxyWinmm_155() {
    __asm { jmp dword ptr [g_winmmProcs + 620] }
}
__declspec(naked) void __cdecl ProxyWinmm_156() {
    __asm { jmp dword ptr [g_winmmProcs + 624] }
}
__declspec(naked) void __cdecl ProxyWinmm_157() {
    __asm { jmp dword ptr [g_winmmProcs + 628] }
}
__declspec(naked) void __cdecl ProxyWinmm_158() {
    __asm { jmp dword ptr [g_winmmProcs + 632] }
}
__declspec(naked) void __cdecl ProxyWinmm_159() {
    __asm { jmp dword ptr [g_winmmProcs + 636] }
}
__declspec(naked) void __cdecl ProxyWinmm_160() {
    __asm { jmp dword ptr [g_winmmProcs + 640] }
}
__declspec(naked) void __cdecl ProxyWinmm_161() {
    __asm { jmp dword ptr [g_winmmProcs + 644] }
}
__declspec(naked) void __cdecl ProxyWinmm_162() {
    __asm { jmp dword ptr [g_winmmProcs + 648] }
}
__declspec(naked) void __cdecl ProxyWinmm_163() {
    __asm { jmp dword ptr [g_winmmProcs + 652] }
}
__declspec(naked) void __cdecl ProxyWinmm_164() {
    __asm { jmp dword ptr [g_winmmProcs + 656] }
}
__declspec(naked) void __cdecl ProxyWinmm_165() {
    __asm { jmp dword ptr [g_winmmProcs + 660] }
}
__declspec(naked) void __cdecl ProxyWinmm_166() {
    __asm { jmp dword ptr [g_winmmProcs + 664] }
}
__declspec(naked) void __cdecl ProxyWinmm_167() {
    __asm { jmp dword ptr [g_winmmProcs + 668] }
}
__declspec(naked) void __cdecl ProxyWinmm_168() {
    __asm { jmp dword ptr [g_winmmProcs + 672] }
}
__declspec(naked) void __cdecl ProxyWinmm_169() {
    __asm { jmp dword ptr [g_winmmProcs + 676] }
}
__declspec(naked) void __cdecl ProxyWinmm_170() {
    __asm { jmp dword ptr [g_winmmProcs + 680] }
}
__declspec(naked) void __cdecl ProxyWinmm_171() {
    __asm { jmp dword ptr [g_winmmProcs + 684] }
}
__declspec(naked) void __cdecl ProxyWinmm_172() {
    __asm { jmp dword ptr [g_winmmProcs + 688] }
}
__declspec(naked) void __cdecl ProxyWinmm_173() {
    __asm { jmp dword ptr [g_winmmProcs + 692] }
}
__declspec(naked) void __cdecl ProxyWinmm_174() {
    __asm { jmp dword ptr [g_winmmProcs + 696] }
}
__declspec(naked) void __cdecl ProxyWinmm_175() {
    __asm { jmp dword ptr [g_winmmProcs + 700] }
}
__declspec(naked) void __cdecl ProxyWinmm_176() {
    __asm { jmp dword ptr [g_winmmProcs + 704] }
}
__declspec(naked) void __cdecl ProxyWinmm_177() {
    __asm { jmp dword ptr [g_winmmProcs + 708] }
}
__declspec(naked) void __cdecl ProxyWinmm_178() {
    __asm { jmp dword ptr [g_winmmProcs + 712] }
}
__declspec(naked) void __cdecl ProxyWinmm_179() {
    __asm { jmp dword ptr [g_winmmProcs + 716] }
}
__declspec(naked) void __cdecl ProxyWinmm_180() {
    __asm { jmp dword ptr [g_winmmProcs + 720] }
}
__declspec(naked) void __cdecl ProxyWinmm_181() {
    __asm { jmp dword ptr [g_winmmProcs + 724] }
}
__declspec(naked) void __cdecl ProxyWinmm_182() {
    __asm { jmp dword ptr [g_winmmProcs + 728] }
}
__declspec(naked) void __cdecl ProxyWinmm_183() {
    __asm { jmp dword ptr [g_winmmProcs + 732] }
}
__declspec(naked) void __cdecl ProxyWinmm_184() {
    __asm { jmp dword ptr [g_winmmProcs + 736] }
}
__declspec(naked) void __cdecl ProxyWinmm_185() {
    __asm { jmp dword ptr [g_winmmProcs + 740] }
}
__declspec(naked) void __cdecl ProxyWinmm_186() {
    __asm { jmp dword ptr [g_winmmProcs + 744] }
}
__declspec(naked) void __cdecl ProxyWinmm_187() {
    __asm { jmp dword ptr [g_winmmProcs + 748] }
}
__declspec(naked) void __cdecl ProxyWinmm_188() {
    __asm { jmp dword ptr [g_winmmProcs + 752] }
}
__declspec(naked) void __cdecl ProxyWinmm_189() {
    __asm { jmp dword ptr [g_winmmProcs + 756] }
}
__declspec(naked) void __cdecl ProxyWinmm_190() {
    __asm { jmp dword ptr [g_winmmProcs + 760] }
}
__declspec(naked) void __cdecl ProxyWinmm_191() {
    __asm { jmp dword ptr [g_winmmProcs + 764] }
}
__declspec(naked) void __cdecl ProxyWinmm_192() {
    __asm { jmp dword ptr [g_winmmProcs + 768] }
}
} // extern "C"
