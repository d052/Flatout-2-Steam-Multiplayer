#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "bot_manager.h"
#include "logger.h"
#include "steam_bridge.h"
#include "update_checker.h"
#include "winmm_proxy.h"
#include "winsock_hook.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>

namespace {

HANDLE g_initThread = nullptr;
PVOID g_vehHandle = nullptr;
std::atomic<bool> g_crashLogged{false};

void LogCrashDetails(const char* kind, EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) {
        return;
    }
    if (g_crashLogged.exchange(true)) {
        return;
    }

    const auto* er = ep->ExceptionRecord;
    const auto* ctx = ep->ContextRecord;

    char modName[MAX_PATH] = "<unknown>";
    uintptr_t modBase = 0;
    HMODULE hMod = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(er->ExceptionAddress), &hMod) && hMod) {
        modBase = reinterpret_cast<uintptr_t>(hMod);
        GetModuleFileNameA(hMod, modName, MAX_PATH);
        const char* slash = strrchr(modName, '\\');
        if (slash) {
            memmove(modName, slash + 1, strlen(slash + 1) + 1);
        }
    }

    const uintptr_t eip = reinterpret_cast<uintptr_t>(er->ExceptionAddress);
    fo2mp::LogInfo("[CRASH][%s] code=0x%08lX addr=0x%08X (%s+0x%08X) info0=0x%08X info1=0x%08X",
                   kind,
                   static_cast<unsigned long>(er->ExceptionCode),
                   static_cast<unsigned>(eip),
                   modName,
                   static_cast<unsigned>(modBase ? (eip - modBase) : 0),
                   er->NumberParameters > 0 ? static_cast<unsigned>(er->ExceptionInformation[0]) : 0U,
                   er->NumberParameters > 1 ? static_cast<unsigned>(er->ExceptionInformation[1]) : 0U);
#if defined(_M_IX86)
    fo2mp::LogInfo("[CRASH] EAX=%08lX EBX=%08lX ECX=%08lX EDX=%08lX ESI=%08lX EDI=%08lX EBP=%08lX ESP=%08lX",
                   ctx->Eax, ctx->Ebx, ctx->Ecx, ctx->Edx, ctx->Esi, ctx->Edi, ctx->Ebp, ctx->Esp);
    auto* sp = reinterpret_cast<const uint32_t*>(ctx->Esp);
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(sp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
        fo2mp::LogInfo("[CRASH] Stack[0..7]: %08X %08X %08X %08X %08X %08X %08X %08X",
                       sp[0], sp[1], sp[2], sp[3], sp[4], sp[5], sp[6], sp[7]);
    }
#endif
}

LONG CALLBACK FatalVehHandler(EXCEPTION_POINTERS* ep) {
    if (ep && ep->ExceptionRecord) {
        const DWORD code = ep->ExceptionRecord->ExceptionCode;
        if (code == EXCEPTION_ACCESS_VIOLATION ||
            code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
            code == EXCEPTION_ILLEGAL_INSTRUCTION ||
            code == EXCEPTION_STACK_OVERFLOW ||
            code == EXCEPTION_ARRAY_BOUNDS_EXCEEDED ||
            code == EXCEPTION_PRIV_INSTRUCTION) {
            LogCrashDetails("VEH", ep);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI UnhandledCrashFilter(EXCEPTION_POINTERS* ep) {
    LogCrashDetails("SEH", ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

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

    SetUnhandledExceptionFilter(&UnhandledCrashFilter);
    g_vehHandle = AddVectoredExceptionHandler(1, &FatalVehHandler);

    fo2mp::InstallWinsockHooks();
    fo2mp::InstallBotHooks();
    fo2mp::StartUpdateCheckAsync();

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
        if (g_vehHandle) {
            RemoveVectoredExceptionHandler(g_vehHandle);
            g_vehHandle = nullptr;
        }
        fo2mp::SteamBridge::Instance().Shutdown();
        fo2mp::RemoveBotHooks();
        fo2mp::RemoveWinsockHooks();
        fo2mp::ShutdownLogger();
        ShutdownWinmmProxy();
    }
    return TRUE;
}
