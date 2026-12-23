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
std::atomic<int> g_crashLogCount{0};

void LogCrashDetails(const char* kind, EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) {
        return;
    }
    if (g_crashLogCount.fetch_add(1) >= 4) {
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
        // Scan stack for FlatOut2.exe / WINMM.dll return addresses
        const uintptr_t stackEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        const size_t maxDwords = (stackEnd > ctx->Esp) ? ((stackEnd - ctx->Esp) / 4) : 0;
        const size_t scanLimit = maxDwords < 128 ? maxDwords : 128;
        char traceBuf[512] = {};
        size_t pos = 0;
        int found = 0;
        for (size_t i = 0; i < scanLimit && found < 16; ++i) {
            uint32_t val = sp[i];
            if (val >= 0x00401000u && val < 0x00652000u) {
                int n = snprintf(traceBuf + pos, sizeof(traceBuf) - pos, " [+%02X]=%08X",
                                 static_cast<unsigned>(i * 4), val);
                if (n > 0 && pos + static_cast<size_t>(n) < sizeof(traceBuf)) {
                    pos += static_cast<size_t>(n);
                }
                ++found;
            }
        }
        if (found > 0) {
            fo2mp::LogInfo("[CRASH] FO2 stack refs:%s", traceBuf);
        }
        // Walk EBP frame chain
        uint32_t frame = ctx->Ebp;
        char ebpBuf[512] = {};
        size_t ebpPos = 0;
        for (int f = 0; f < 10 && frame >= ctx->Esp && frame + 8 <= stackEnd && (frame & 3) == 0; ++f) {
            const auto* fp = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(frame));
            uint32_t nextFrame = fp[0];
            uint32_t retAddr = fp[1];
            int n = snprintf(ebpBuf + ebpPos, sizeof(ebpBuf) - ebpPos, " %08X", retAddr);
            if (n > 0 && ebpPos + static_cast<size_t>(n) < sizeof(ebpBuf)) {
                ebpPos += static_cast<size_t>(n);
            }
            if (nextFrame <= frame) {
                break;
            }
            frame = nextFrame;
        }
        if (ebpPos > 0) {
            fo2mp::LogInfo("[CRASH] EBP chain:%s", ebpBuf);
        }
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
            code == EXCEPTION_PRIV_INSTRUCTION ||
            code == 0xC0000374u || // STATUS_HEAP_CORRUPTION
            code == 0xC0000409u || // STATUS_STACK_BUFFER_OVERRUN
            code == 0xC0000025u || // STATUS_NONCONTINUABLE_EXCEPTION
            code == 0xC0000026u) { // STATUS_INVALID_DISPOSITION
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
            fo2mp::InstallEarlySlotPatches();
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
