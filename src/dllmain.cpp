#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "logger.h"
#include "steam_bridge.h"
#include "winmm_proxy.h"
#include "winsock_hook.h"

#include <cwchar>

namespace {

HANDLE g_initThread = nullptr;

bool IsFlatOut2Process() {
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return false;
    }
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? (name + 1) : path;
    return _wcsicmp(name, L"FlatOut2.exe") == 0;
}

DWORD WINAPI InitModThread(LPVOID) {
    fo2mp::InitLogger();
    fo2mp::LogInfo("FlatOut2.exe detected, initializing FO2MP native Steam Relay bridge.");

    fo2mp::InstallWinsockHooks();

    // Wait up to 15s for fo2_zoom.dll to load and initialize steam_api.dll
    for (int i = 0; i < 60; ++i) {
        if (fo2mp::SteamBridge::Instance().Initialize()) {
            break;
        }
        Sleep(250);
    }
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        if (!InitWinmmProxy()) {
            return FALSE;
        }
        if (IsFlatOut2Process()) {
            g_initThread = CreateThread(nullptr, 0, InitModThread, nullptr, 0, nullptr);
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (g_initThread) {
            WaitForSingleObject(g_initThread, 500);
            CloseHandle(g_initThread);
            g_initThread = nullptr;
        }
        fo2mp::SteamBridge::Instance().Shutdown();
        fo2mp::RemoveWinsockHooks();
        fo2mp::ShutdownLogger();
        ShutdownWinmmProxy();
    }
    return TRUE;
}
