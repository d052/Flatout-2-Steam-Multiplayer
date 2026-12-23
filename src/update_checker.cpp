#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

#include "logger.h"
#include "update_checker.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>

namespace fo2mp {
namespace {

std::atomic<bool> g_checkStarted{false};
std::atomic<bool> g_updateAvailable{false};
std::atomic<int> g_remoteMajor{0};
std::atomic<int> g_remoteMinor{0};
std::atomic<int> g_remotePatch{0};

bool ParseSemVer(const std::string& tag, int* maj, int* min, int* pat) {
    const char* s = tag.c_str();
    if (*s == 'v' || *s == 'V') {
        ++s;
    }
    int a = 0, b = 0, c = 0;
    int parsed = std::sscanf(s, "%d.%d.%d", &a, &b, &c);
    if (parsed < 2 || a < 0 || b < 0 || c < 0) {
        return false;
    }
    *maj = a;
    *min = b;
    *pat = (parsed >= 3) ? c : 0;
    return true;
}

bool IsNewerVersion(int rMaj, int rMin, int rPat) {
    if (rMaj != kModVersionMajor) return rMaj > kModVersionMajor;
    if (rMin != kModVersionMinor) return rMin > kModVersionMinor;
    return rPat > kModVersionPatch;
}

void UpdateCheckWorker() {
    HINTERNET hSession = WinHttpOpen(
        L"FO2MP-UpdateCheck/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) {
        return;
    }

    WinHttpSetTimeouts(hSession, 4000, 4000, 4000, 4000);

    HINTERNET hConnect = WinHttpConnect(hSession, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"HEAD",
        L"/d052/Flatout-2-Steam-Multiplayer/releases/latest",
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);

    if (hRequest) {
        DWORD disableRedirects = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_DISABLE_FEATURE, &disableRedirects, sizeof(disableRedirects));

        if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hRequest, nullptr)) {
            DWORD locSize = 0;
            WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &locSize, WINHTTP_NO_HEADER_INDEX);
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && locSize > 0 && locSize < 2048) {
                std::wstring locW(locSize / sizeof(wchar_t), L'\0');
                if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, &locW[0], &locSize, WINHTTP_NO_HEADER_INDEX)) {
                    std::string loc;
                    loc.reserve(locW.size());
                    for (wchar_t ch : locW) {
                        if (ch == L'\0') break;
                        loc.push_back((ch >= 0 && ch < 128) ? static_cast<char>(ch) : '?');
                    }
                    const std::string marker = "/releases/tag/";
                    const size_t pos = loc.find(marker);
                    if (pos != std::string::npos) {
                        std::string tag = loc.substr(pos + marker.size());
                        const size_t cut = tag.find_first_of("/?# \r\n");
                        if (cut != std::string::npos) {
                            tag.resize(cut);
                        }
                        int rMaj = 0, rMin = 0, rPat = 0;
                        if (ParseSemVer(tag, &rMaj, &rMin, &rPat)) {
                            if (IsNewerVersion(rMaj, rMin, rPat)) {
                                g_remoteMajor.store(rMaj);
                                g_remoteMinor.store(rMin);
                                g_remotePatch.store(rPat);
                                g_updateAvailable.store(true);
                                LogInfo("[UPDATE] New version available: v%d.%d.%d (current: v%d.%d.%d)",
                                        rMaj, rMin, rPat, kModVersionMajor, kModVersionMinor, kModVersionPatch);
                            } else {
                                LogInfo("[UPDATE] Up to date (current: v%d.%d.%d, latest: v%d.%d.%d)",
                                        kModVersionMajor, kModVersionMinor, kModVersionPatch, rMaj, rMin, rPat);
                            }
                        }
                    }
                }
            }
        }
        WinHttpCloseHandle(hRequest);
    }

    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
}

} // namespace

void StartUpdateCheckAsync() {
    if (g_checkStarted.exchange(true)) {
        return;
    }
    std::thread(UpdateCheckWorker).detach();
}

bool GetAvailableUpdateVersion(int* outMajor, int* outMinor, int* outPatch) {
    if (!g_updateAvailable.load()) {
        if (outMajor) *outMajor = 0;
        if (outMinor) *outMinor = 0;
        if (outPatch) *outPatch = 0;
        return false;
    }
    if (outMajor) *outMajor = g_remoteMajor.load();
    if (outMinor) *outMinor = g_remoteMinor.load();
    if (outPatch) *outPatch = g_remotePatch.load();
    return true;
}

} // namespace fo2mp
