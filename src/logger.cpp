#include "logger.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace fo2mp {
namespace {

std::mutex g_logMutex;
FILE* g_logFile = nullptr;
DWORD g_startTick = 0;

} // namespace

void InitLogger() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        return;
    }

    wchar_t exePath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return;
    }

    wchar_t* lastSlash = wcsrchr(exePath, L'\\');
    if (lastSlash) {
        *(lastSlash + 1) = L'\0';
    }

    wchar_t logPath[MAX_PATH] = {};
    _snwprintf_s(logPath, MAX_PATH, _TRUNCATE, L"%sfo2mp.log", exePath);

    wchar_t prevLogPath[MAX_PATH] = {};
    _snwprintf_s(prevLogPath, MAX_PATH, _TRUNCATE, L"%sfo2mp_prev.log", exePath);
    CopyFileW(logPath, prevLogPath, FALSE);

    _wfopen_s(&g_logFile, logPath, L"w");
    g_startTick = GetTickCount();
    if (g_logFile) {
        fprintf(g_logFile, "=== FlatOut 2 Multiplayer Diagnostic Log ===\n");
        fflush(g_logFile);
    }
}

void ShutdownLogger() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        fprintf(g_logFile, "=== Log closed ===\n");
        fflush(g_logFile);
        fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void LogInfo(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logFile) {
        return;
    }

    DWORD elapsed = GetTickCount() - g_startTick;
    DWORD tid = GetCurrentThreadId();
    fprintf(g_logFile, "[%7lu ms][T:%04lu] ",
            static_cast<unsigned long>(elapsed),
            static_cast<unsigned long>(tid));

    va_list args;
    va_start(args, fmt);
    vfprintf(g_logFile, fmt, args);
    va_end(args);

    fputc('\n', g_logFile);
    fflush(g_logFile);
}

void LogHexPreview(const char* tag, const void* data, int len) {
    if (!data || len <= 0) {
        LogInfo("%s (empty, len=%d)", tag, len);
        return;
    }

    const auto* bytes = static_cast<const unsigned char*>(data);
    constexpr int kMaxPreview = 768;
    int previewLen = len < kMaxPreview ? len : kMaxPreview;
    char hexBuf[kMaxPreview * 3 + 1] = {};
    char asciiBuf[kMaxPreview + 1] = {};

    for (int i = 0; i < previewLen; ++i) {
        sprintf_s(hexBuf + i * 3, 4, "%02X ", bytes[i]);
        unsigned char c = bytes[i];
        asciiBuf[i] = (c >= 32 && c < 127) ? static_cast<char>(c) : '.';
    }
    asciiBuf[previewLen] = '\0';

    LogInfo("%s len=%d%s | %s| \"%s\"",
            tag,
            len,
            len > previewLen ? " (truncated)" : "",
            hexBuf,
            asciiBuf);
}

} // namespace fo2mp
