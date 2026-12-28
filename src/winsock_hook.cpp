#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "winsock_hook.h"
#include "logger.h"
#include "steam_bridge.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fo2mp {
namespace {

using fn_socket_t = SOCKET(WSAAPI*)(int, int, int);
using fn_WSASocketA_t = SOCKET(WSAAPI*)(int, int, int, LPWSAPROTOCOL_INFOA, GROUP, DWORD);
using fn_WSASocketW_t = SOCKET(WSAAPI*)(int, int, int, LPWSAPROTOCOL_INFOW, GROUP, DWORD);
using fn_bind_t = int(WSAAPI*)(SOCKET, const sockaddr*, int);
using fn_connect_t = int(WSAAPI*)(SOCKET, const sockaddr*, int);
using fn_WSAConnect_t = int(WSAAPI*)(SOCKET, const sockaddr*, int, LPWSABUF, LPWSABUF, LPQOS, LPQOS);
using fn_closesocket_t = int(WSAAPI*)(SOCKET);
using fn_getsockname_t = int(WSAAPI*)(SOCKET, sockaddr*, int*);
using fn_sendto_t = int(WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
using fn_recvfrom_t = int(WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
using fn_WSASendTo_t = int(WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, const sockaddr*, int, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
using fn_WSARecvFrom_t = int(WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, LPDWORD, sockaddr*, LPINT, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
using fn_WSAGetOverlappedResult_t = BOOL(WSAAPI*)(SOCKET, LPWSAOVERLAPPED, LPDWORD, BOOL, LPDWORD);
using fn_send_t = int(WSAAPI*)(SOCKET, const char*, int, int);
using fn_WSASend_t = int(WSAAPI*)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
using fn_gethostbyname_t = hostent*(WSAAPI*)(const char*);
using fn_getaddrinfo_t = int(WSAAPI*)(PCSTR, PCSTR, const ADDRINFOA*, PADDRINFOA*);
using fn_WSAAsyncGetHostByName_t = HANDLE(WSAAPI*)(HWND, u_int, const char*, char*, int);

fn_socket_t g_orig_socket = nullptr;
fn_WSASocketA_t g_orig_WSASocketA = nullptr;
fn_WSASocketW_t g_orig_WSASocketW = nullptr;
fn_bind_t g_orig_bind = nullptr;
fn_connect_t g_orig_connect = nullptr;
fn_WSAConnect_t g_orig_WSAConnect = nullptr;
fn_closesocket_t g_orig_closesocket = nullptr;
fn_getsockname_t g_orig_getsockname = nullptr;
fn_sendto_t g_orig_sendto = nullptr;
fn_recvfrom_t g_orig_recvfrom = nullptr;
fn_WSASendTo_t g_orig_WSASendTo = nullptr;
fn_WSARecvFrom_t g_orig_WSARecvFrom = nullptr;
fn_WSAGetOverlappedResult_t g_orig_WSAGetOverlappedResult = nullptr;
fn_send_t g_orig_send = nullptr;
fn_WSASend_t g_orig_WSASend = nullptr;
fn_gethostbyname_t g_orig_gethostbyname = nullptr;
fn_getaddrinfo_t g_orig_getaddrinfo = nullptr;
fn_WSAAsyncGetHostByName_t g_orig_WSAAsyncGetHostByName = nullptr;

struct PendingRecv {
    SOCKET s;
    const char* buf;
    sockaddr* from;
    LPINT fromLen;
};

struct VirtualDest {
    uint32_t ipNet;
    uint16_t portHost;
};

std::mutex g_stateMutex;
std::unordered_map<SOCKET, uint16_t> g_gameSockets; // socket -> bound port (23756 or 23757)
std::unordered_set<SOCKET> g_extraGameSockets;    // non-Steam sockets created during active session
std::unordered_map<SOCKET, VirtualDest> g_connectedVirtual; // connect()ed virtual peer sockets
std::unordered_map<SOCKET, VirtualDest> g_ephemeralQueryPeers; // ephemeral UDP socket -> virtual peer
SOCKET g_qr2ClientReplySock = INVALID_SOCKET;
SOCKET g_qr2MasterReplySock = INVALID_SOCKET;
std::atomic<uint16_t> g_qr2MasterReplyPortHost{0};
std::string g_localDataChecksum;
std::unordered_map<LPWSAOVERLAPPED, PendingRecv> g_pendingRecvs;
std::atomic<bool> g_hooksInstalled{false};
std::atomic<int> g_onlineTraceBudget{16};
std::atomic<uint32_t> g_asyncHandleSeq{1};
std::atomic<bool> g_sb2CapRunning{false};
std::thread g_sb2CapThread;
std::thread g_qr2Thread;
SOCKET g_sb2ListenSock = INVALID_SOCKET;
SOCKET g_qr2ListenSock = INVALID_SOCKET;
std::atomic<uint16_t> g_sb2BoundPort{0};
std::atomic<bool> g_qr2ServerBound{false};

uint8_t EnctypexFunc5(uint8_t table[256], int limit, const uint8_t* key, int keyLen, int* n1, uint8_t* n2) {
    if (limit <= 0) {
        return 0;
    }
    int mask = 1;
    while (mask < limit) {
        mask = (mask << 1) + 1;
    }
    int retry = 0;
    uint32_t rtn = 0;
    for (;;) {
        uint8_t b = static_cast<uint8_t>(table[*n2] + key[*n1]);
        *n2 = b;
        ++(*n1);
        if (*n1 >= keyLen) {
            *n1 = 0;
            *n2 = static_cast<uint8_t>(*n2 + static_cast<uint8_t>(keyLen));
        }
        rtn = static_cast<uint32_t>(*n2) & static_cast<uint32_t>(mask);
        ++retry;
        if (retry > 11 && limit > 0) {
            rtn %= static_cast<uint32_t>(limit);
        }
        if (rtn <= static_cast<uint32_t>(limit)) {
            break;
        }
    }
    return static_cast<uint8_t>(rtn);
}

void EnctypexInit(uint8_t encxkey[261], const uint8_t* validate, int validateLen) {
    for (int i = 0; i < 256; ++i) {
        encxkey[i] = static_cast<uint8_t>(i);
    }
    int n1 = 0;
    uint8_t n2 = 0;
    for (int i = 255; i >= 0; --i) {
        uint8_t t = EnctypexFunc5(encxkey, i, validate, validateLen, &n1, &n2);
        std::swap(encxkey[i], encxkey[t]);
    }
    encxkey[256] = encxkey[1];
    encxkey[257] = encxkey[3];
    encxkey[258] = encxkey[5];
    encxkey[259] = encxkey[7];
    encxkey[260] = encxkey[n2];
}

uint8_t EnctypexEncryptByte(uint8_t encxkey[261], uint8_t plain) {
    uint8_t& s0 = encxkey[256];
    uint8_t& s1 = encxkey[257];
    uint8_t& s2 = encxkey[258];
    uint8_t& s3 = encxkey[259];
    uint8_t& s4 = encxkey[260];

    s1 = static_cast<uint8_t>(s1 + encxkey[s0]);
    s0 = static_cast<uint8_t>(s0 + 1);
    uint8_t tmp = encxkey[s4];
    encxkey[s4] = encxkey[s1];
    encxkey[s1] = encxkey[s3];
    encxkey[s3] = encxkey[s0];
    encxkey[s0] = tmp;
    s2 = static_cast<uint8_t>(s2 + encxkey[tmp]);

    uint8_t idx1 = static_cast<uint8_t>(encxkey[s3] + encxkey[s1] + encxkey[s4]);
    uint8_t a = encxkey[encxkey[idx1]];
    uint8_t idx2 = static_cast<uint8_t>(encxkey[s2] + encxkey[s0]);
    uint8_t b = encxkey[idx2];

    uint8_t cipher = static_cast<uint8_t>(a ^ b ^ plain);
    s3 = plain;
    s4 = cipher;
    return cipher;
}

std::string FindQr2Field(const DiscoveredLobbyInfo& lobby, const char* key) {
    for (const auto& kv : lobby.qr2Fields) {
        if (kv.first == key) {
            return kv.second;
        }
    }
    return {};
}

std::string ExtractFilterEqValue(const std::string& filter, const char* keyPrefix) {
    size_t pos = filter.find(keyPrefix);
    if (pos == std::string::npos) {
        return {};
    }
    pos += std::strlen(keyPrefix);
    size_t end = filter.find('\'', pos);
    if (end == std::string::npos) {
        return {};
    }
    return filter.substr(pos, end - pos);
}

void AppendCStr(std::vector<uint8_t>& dst, const std::string& s) {
    dst.insert(dst.end(), s.begin(), s.end());
    dst.push_back(0);
}

const char* MapQr2KeyId(uint8_t id) {
    switch (id) {
        case 1: return "hostname";
        case 2: return "gamename";
        case 3: return "gamever";
        case 4: return "hostport";
        case 5: return "mapname";
        case 6: return "gametype";
        case 7: return "gamevariant";
        case 8: return "numplayers";
        case 9: return "numteams";
        case 10: return "maxplayers";
        case 11: return "gamemode";
        case 12: return "teamplay";
        case 13: return "fraglimit";
        case 14: return "teamfraglimit";
        case 15: return "timeleft";
        case 16: return "password";
        case 101: return "hostkey";
        case 102: return "tournament_type";
        case 103: return "car_type";
        case 104: return "car_class";
        case 105: return "timelimit";
        case 106: return "datachecksum";
        case 107: return "races_p";
        case 108: return "derbies_p";
        case 109: return "stunts_p";
        case 110: return "normal_race_p";
        case 111: return "pong_race_p";
        case 112: return "wreck_derby_p";
        case 113: return "survivor_derby_p";
        case 114: return "frag_derby_p";
        case 115: return "tag_p";
        default: return nullptr;
    }
}

std::string TruncateUtf8Chars(const std::string& s, size_t maxChars) {
    size_t i = 0;
    size_t chars = 0;
    while (i < s.size() && chars < maxChars) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        size_t step = 1;
        if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > s.size()) {
            break;
        }
        i += step;
        ++chars;
    }
    return s.substr(0, i);
}

std::string FormatQr2FieldValue(const DiscoveredLobbyInfo& lobby, const char* key) {
    if (!key || !key[0]) {
        return {};
    }
    std::string k(key);
    std::string val = FindQr2Field(lobby, key);
    if (k == "hostname") {
        // Prefer UTF-8 roomName from fo2_adv/fo2_name over QR2 hostname,
        // because FlatOut 2's QR2 sender truncates UTF-16 Cyrillic chars to low bytes.
        std::string baseName = !lobby.roomName.empty() ? lobby.roomName : (!val.empty() ? val : "FO2 Room");
        std::string prefix;
        if (lobby.pingMs >= 0) {
            char pbuf[24] = {};
            _snprintf_s(pbuf, sizeof(pbuf), _TRUNCATE, "[%dms] ", lobby.pingMs);
            prefix += pbuf;
        }
        std::string localChecksum;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            localChecksum = g_localDataChecksum;
        }
        std::string roomChecksum = FindQr2Field(lobby, "datachecksum");
        if (!localChecksum.empty() && !roomChecksum.empty() && roomChecksum != localChecksum) {
            prefix += "[mode] ";
        }
        if (lobby.inRace) {
            prefix += "[IN RACE] ";
        }
        if (lobby.botCount > 0) {
            char bbuf[24] = {};
            _snprintf_s(bbuf, sizeof(bbuf), _TRUNCATE, "[%d BOT] ", lobby.botCount);
            prefix += bbuf;
        }
        return TruncateUtf8Chars(prefix + baseName, 48);
    }
    if (k == "numplayers") {
        int qrNum = !val.empty() ? std::atoi(val.c_str()) : 0;
        int total = (std::max)((std::max)(1, lobby.memberCount + lobby.botCount), qrNum);
        std::string qrMax = FindQr2Field(lobby, "maxplayers");
        int maxPlayers = !qrMax.empty() ? std::atoi(qrMax.c_str()) : lobby.maxMembers;
        if (maxPlayers <= 0) maxPlayers = 8;
        // If lobby is only full because of AI bots, report maxPlayers - 1 so clients can join
        // and the host automatically frees a bot slot for the incoming player.
        if (!lobby.inRace && lobby.botCount > 0 && lobby.memberCount < maxPlayers && total >= maxPlayers) {
            total = maxPlayers - 1;
        }
        return std::to_string(total);
    }
    if (k == "maxplayers") {
        int maxPlayers = !val.empty() ? std::atoi(val.c_str()) : lobby.maxMembers;
        if (maxPlayers <= 0) maxPlayers = 8;
        return std::to_string(maxPlayers);
    }
    if (k == "hostkey") {
        return !val.empty() ? val : std::to_string(static_cast<int32_t>(lobby.lobbyId & 0x7FFFFFFFu));
    }
    if (!val.empty()) {
        return val;
    }
    if (k == "tournament_type") return "";
    if (k == "gamemode") return lobby.inRace ? "closedplaying" : "openwaiting";
    if (k == "gamever") return "FO14";
    if (k == "gametype") return "race";
    if (k == "gamevariant") return "normal_race";
    if (k == "races_p" || k == "normal_race_p") return "100";
    return "0";
}

std::vector<uint8_t> BuildLocalQr2Reply(uint32_t destIpNet, const uint8_t* req, int reqLen) {
    if (!req || reqLen < 8 || req[0] != 0xFE || req[1] != 0xFD || req[2] != 0x00) {
        return {};
    }
    auto lobbies = SteamBridge::Instance().GetDiscoveredLobbiesSnapshot();
    const DiscoveredLobbyInfo* match = nullptr;
    for (const auto& l : lobbies) {
        if (l.virtualIpNet == destIpNet) {
            match = &l;
            break;
        }
    }
    if (!match) {
        return {};
    }

    std::vector<uint8_t> reply;
    reply.reserve(600);
    reply.push_back(0x00);
    reply.push_back(req[3]);
    reply.push_back(req[4]);
    reply.push_back(req[5]);
    reply.push_back(req[6]);

    if (req[7] == 0xFF) {
        bool splitnum = (reqLen >= 11 && req[10] == 0x01);
        if (splitnum) {
            AppendCStr(reply, "splitnum");
            reply.push_back(0x80);
            reply.push_back(0x00);
        }
        static const char* kCoreOrder[] = {
            "hostkey", "hostname", "gamever", "gametype", "gamevariant",
            "gamemode", "numplayers", "maxplayers"
        };
        std::unordered_set<std::string> emitted;
        for (const char* ck : kCoreOrder) {
            AppendCStr(reply, ck);
            AppendCStr(reply, FormatQr2FieldValue(*match, ck));
            emitted.insert(ck);
        }
        for (const auto& kv : match->qr2Fields) {
            if (kv.first.empty() || emitted.count(kv.first)) {
                continue;
            }
            AppendCStr(reply, kv.first);
            AppendCStr(reply, kv.second);
            emitted.insert(kv.first);
        }
        reply.push_back(0x00);
        if (splitnum) {
            reply.push_back(0x01);
            reply.push_back(0x00);
            reply.push_back(0x02);
            reply.push_back(0x00);
        } else {
            reply.push_back(0x00);
            reply.push_back(0x00);
            reply.push_back(0x00);
        }
        return reply;
    }

    uint8_t numKeys = req[7];
    if (8 + static_cast<int>(numKeys) > reqLen) {
        return {};
    }
    for (uint8_t i = 0; i < numKeys; ++i) {
        const char* name = MapQr2KeyId(req[8 + i]);
        if (name) {
            AppendCStr(reply, FormatQr2FieldValue(*match, name));
        } else {
            reply.push_back(0x00);
        }
    }
    return reply;
}

std::vector<uint8_t> BuildSb2ResponsePacket(const uint8_t* req, int reqLen) {
    if (!req || reqLen < 24 || req[2] != 0x00 || req[4] != 0x03) {
        return {};
    }

    int pos = 9;
    while (pos < reqLen && req[pos] != 0) ++pos; // skip gamenamefor
    if (pos >= reqLen) return {};
    ++pos;
    while (pos < reqLen && req[pos] != 0) ++pos; // skip gamename
    if (pos + 9 > reqLen) return {};
    ++pos;

    uint8_t challenge[8]{};
    std::memcpy(challenge, req + pos, 8);
    pos += 8;

    int fStart = pos;
    while (pos < reqLen && req[pos] != 0) ++pos;
    if (pos >= reqLen) return {};
    std::string filter(reinterpret_cast<const char*>(req + fStart), static_cast<size_t>(pos - fStart));
    ++pos;

    int kStart = pos;
    while (pos < reqLen && req[pos] != 0) ++pos;
    if (pos >= reqLen) return {};
    std::string fieldSpec(reinterpret_cast<const char*>(req + kStart), static_cast<size_t>(pos - kStart));

    std::vector<std::string> fields;
    {
        size_t i = 0;
        while (i < fieldSpec.size()) {
            while (i < fieldSpec.size() && fieldSpec[i] == '\\') ++i;
            size_t j = i;
            while (j < fieldSpec.size() && fieldSpec[j] != '\\') ++j;
            if (j > i) {
                fields.push_back(fieldSpec.substr(i, j - i));
            }
            i = j;
        }
    }
    if (fields.empty()) {
        fields = {
            "hostname", "numplayers", "maxplayers", "gamemode", "gamevariant",
            "timelimit", "hostkey", "tournament_type", "races_p", "derbies_p",
            "stunts_p", "normal_race_p", "pong_race_p", "wreck_derby_p",
            "survivor_derby_p", "frag_derby_p", "tag_p"
        };
    }

    auto lobbies = SteamBridge::Instance().RefreshOnlineLobbiesAndSnapshot(1500);
    std::string wantChecksum = ExtractFilterEqValue(filter, "datachecksum='");
    if (!wantChecksum.empty()) {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_localDataChecksum = wantChecksum;
    }
    bool requireNoPassword = (filter.find("password=0") != std::string::npos);
    bool requireNotFull = (filter.find("numplayers < maxplayers") != std::string::npos);

    std::vector<uint8_t> plain;
    plain.reserve(512);
    // 4B client public IP (127.0.0.1) + 2B default port (htons(23756))
    plain.push_back(127);
    plain.push_back(0);
    plain.push_back(0);
    plain.push_back(1);
    plain.push_back(0x5C);
    plain.push_back(0xCC);

    // Fields table (KEYTYPE_STRING = 0 for all fields)
    if (fields.size() > 250) fields.resize(250);
    plain.push_back(static_cast<uint8_t>(fields.size()));
    for (const auto& f : fields) {
        plain.push_back(0x00); // KEYTYPE_STRING
        AppendCStr(plain, f);
    }

    // 0 popular values -> every string key uses inline 0xFF + value\0
    plain.push_back(0x00);

    size_t serverCount = 0;
    for (const auto& lobby : lobbies) {
        if (lobby.hostSteamId == 0 || lobby.virtualIpNet == 0 || lobby.qr2Fields.empty()) {
            LogInfo("SB2-Skip room=\"%s\" host=%llu reason=lan_only(qr2=%zu)",
                    lobby.roomName.c_str(),
                    static_cast<unsigned long long>(lobby.hostSteamId),
                    lobby.qr2Fields.size());
            continue; // Skip LAN-only lobbies in Online (GameSpy) server browser
        }
        std::string qrStateChanged = FindQr2Field(lobby, "statechanged");
        std::string qrGameMode = FindQr2Field(lobby, "gamemode");
        std::string qrGameType = FindQr2Field(lobby, "gametype");
        std::string qrMaxCheck = FindQr2Field(lobby, "maxplayers");
        if (qrStateChanged == "2" || qrGameMode == "exiting" || qrMaxCheck == "0" || qrGameType.empty()) {
            LogInfo("SB2-Skip room=\"%s\" host=%llu reason=exiting_or_empty_qr2(sc=%s gm=%s gt=%s max=%s)",
                    lobby.roomName.c_str(),
                    static_cast<unsigned long long>(lobby.hostSteamId),
                    qrStateChanged.c_str(), qrGameMode.c_str(), qrGameType.c_str(), qrMaxCheck.c_str());
            continue;
        }
        std::string qrChecksum = FindQr2Field(lobby, "datachecksum");
        bool isModded = (!wantChecksum.empty() && !qrChecksum.empty() && qrChecksum != wantChecksum);
        if (isModded) {
            LogInfo("SB2-Modded room=\"%s\" host=%llu (room=%s want=%s)",
                    lobby.roomName.c_str(),
                    static_cast<unsigned long long>(lobby.hostSteamId),
                    qrChecksum.c_str(), wantChecksum.c_str());
        }
        std::string qrPass = FindQr2Field(lobby, "password");
        if (requireNoPassword && !qrPass.empty() && qrPass != "0") {
            LogInfo("SB2-Skip room=\"%s\" host=%llu reason=password(val=%s)",
                    lobby.roomName.c_str(),
                    static_cast<unsigned long long>(lobby.hostSteamId),
                    qrPass.c_str());
            continue;
        }
        std::string qrMax = FindQr2Field(lobby, "maxplayers");
        int maxPlayers = !qrMax.empty() ? std::atoi(qrMax.c_str()) : lobby.maxMembers;
        if (maxPlayers <= 0) maxPlayers = 8;
        int curPlayers = std::max(1, lobby.memberCount);
        (void)requireNotFull; // Always show full lobbies in browser list

        // flags: 0x40 (HAS_KEYS_FLAG) | 0x10 (HAS_NONSTANDARD_PORT_FLAG) | 0x01 (UNSOLICITED_UDP_FLAG)
        plain.push_back(0x51);
        const auto* ipBytes = reinterpret_cast<const uint8_t*>(&lobby.virtualIpNet);
        plain.insert(plain.end(), ipBytes, ipBytes + 4);
        plain.push_back(0x5C);
        plain.push_back(0xCC);

        for (const auto& f : fields) {
            std::string val = FindQr2Field(lobby, f.c_str());
            if (f == "hostname") {
                std::string baseName = !lobby.roomName.empty() ? lobby.roomName : (!val.empty() ? val : "FO2 Room");
                std::string prefix;
                if (lobby.pingMs >= 0) {
                    char pbuf[24] = {};
                    _snprintf_s(pbuf, sizeof(pbuf), _TRUNCATE, "[%dms] ", lobby.pingMs);
                    prefix += pbuf;
                }
                if (isModded) {
                    prefix += "[mode] ";
                }
                val = TruncateUtf8Chars(prefix + baseName, 48);
            } else if (f == "numplayers") {
                val = std::to_string(curPlayers);
            } else if (f == "maxplayers") {
                val = std::to_string(maxPlayers);
            } else if (val.empty()) {
                if (f == "gamemode") val = "openwaiting";
                else if (f == "gamevariant") val = "normal_race";
                else if (f == "hostkey") val = std::to_string(static_cast<int32_t>(lobby.lobbyId & 0x7FFFFFFFu));
                else if (f == "races_p" || f == "normal_race_p") val = "100";
                else val = "0";
            }

            plain.push_back(0xFF);
            AppendCStr(plain, val);
        }
        ++serverCount;
    }

    // End-of-list sentinel: flags=0x00 + 0xFFFFFFFF
    plain.push_back(0x00);
    plain.push_back(0xFF);
    plain.push_back(0xFF);
    plain.push_back(0xFF);
    plain.push_back(0xFF);

    // Enctypex wire header: d0=2 -> (2 ^ 0xEC) = 0xEE, 2 dummy bytes, h2_len=0 -> (0 ^ 0xEA) = 0xEA
    std::vector<uint8_t> wire;
    wire.reserve(4 + plain.size());
    wire.push_back(0xEE);
    wire.push_back(0x00);
    wire.push_back(0x00);
    wire.push_back(0xEA);

    uint8_t encxkey[261]{};
    EnctypexInit(encxkey, challenge, 8);
    for (uint8_t b : plain) {
        wire.push_back(EnctypexEncryptByte(encxkey, b));
    }

    LogInfo("SB2-MasterReply(28910): rooms=%zu/%zu wireLen=%zu",
            serverCount, lobbies.size(), wire.size());
    return wire;
}

bool SendAllTcp(SOCKET s, const uint8_t* data, int len) {
    int sent = 0;
    while (sent < len) {
        int n = send(s, reinterpret_cast<const char*>(data + sent), len - sent, 0);
        if (n <= 0) {
            return false;
        }
        sent += n;
    }
    return true;
}

void Sb2CaptureThreadProc() {
    if (!g_orig_socket || !g_orig_bind || !g_orig_closesocket) {
        return;
    }
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        LogInfo("SB2 master WSAStartup() failed: %d", WSAGetLastError());
        return;
    }
    SOCKET srv = g_orig_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) {
        LogInfo("SB2 master socket() failed: %d", WSAGetLastError());
        WSACleanup();
        return;
    }
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(28910);
    if (g_orig_bind(srv, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        int err28910 = WSAGetLastError();
        addr.sin_port = 0;
        if (g_orig_bind(srv, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
            LogInfo("SB2 master bind(127.0.0.1:28910) failed (%d) and ephemeral fallback failed (%d)",
                    err28910, WSAGetLastError());
            g_orig_closesocket(srv);
            WSACleanup();
            return;
        }
        LogInfo("SB2 master port 28910 busy (%d); using ephemeral loopback port fallback.", err28910);
    }
    sockaddr_in boundAddr{};
    int boundLen = sizeof(boundAddr);
    uint16_t boundPort = 28910;
    if (getsockname(srv, reinterpret_cast<sockaddr*>(&boundAddr), &boundLen) == 0) {
        boundPort = ntohs(boundAddr.sin_port);
    }
    if (listen(srv, 4) != 0) {
        LogInfo("SB2 master listen() failed: %d", WSAGetLastError());
        g_orig_closesocket(srv);
        WSACleanup();
        return;
    }
    g_sb2ListenSock = srv;
    g_sb2BoundPort.store(boundPort);
    LogInfo("SB2 Steam master server ready on 127.0.0.1:%u", static_cast<unsigned>(boundPort));

    while (g_sb2CapRunning.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        timeval tv{0, 100000};
        int sel = select(0, &rfds, nullptr, nullptr, &tv);
        if (sel <= 0) {
            continue;
        }
        SOCKET cli = accept(srv, nullptr, nullptr);
        if (cli == INVALID_SOCKET) {
            continue;
        }
        DWORD rto = 500;
        setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rto), sizeof(rto));
        uint8_t buf[2048] = {};
        int total = 0;
        int expected = 0;
        while (total < static_cast<int>(sizeof(buf))) {
            int n = recv(cli, reinterpret_cast<char*>(buf + total), static_cast<int>(sizeof(buf)) - total, 0);
            if (n <= 0) {
                break;
            }
            total += n;
            if (expected == 0 && total >= 2) {
                expected = (static_cast<int>(buf[0]) << 8) | static_cast<int>(buf[1]);
                if (expected < 10 || expected > static_cast<int>(sizeof(buf))) {
                    expected = total;
                }
            }
            if (expected > 0 && total >= expected) {
                break;
            }
        }
        if (total > 0) {
            std::vector<uint8_t> reply = BuildSb2ResponsePacket(buf, total);
            bool sentOk = !reply.empty() && SendAllTcp(cli, reply.data(), static_cast<int>(reply.size()));
            if (!sentOk) {
                LogInfo("SB2 master send failed or empty reply (reqLen=%d err=%d)", total, WSAGetLastError());
            }
            // Wait up to 1500ms for client to parse & close; do NOT shutdown(SD_SEND) early
            // because FlatOut2's socket thread (0x00503503) loops on recv() == 0.
            DWORD waitCloseTo = 1500;
            setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&waitCloseTo), sizeof(waitCloseTo));
            char drainBuf[128];
            while (recv(cli, drainBuf, sizeof(drainBuf), 0) > 0) {}
        }
        g_orig_closesocket(cli);
    }

    g_sb2BoundPort.store(0);
    g_sb2ListenSock = INVALID_SOCKET;
    g_orig_closesocket(srv);
    WSACleanup();
}

void Qr2ServerThreadProc() {
    if (!g_orig_socket || !g_orig_bind || !g_orig_closesocket || !g_orig_sendto || !g_orig_recvfrom) {
        return;
    }
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        LogInfo("QR2 server WSAStartup() failed: %d", WSAGetLastError());
        return;
    }
    SOCKET srv = g_orig_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (srv == INVALID_SOCKET) {
        LogInfo("QR2 server socket() failed: %d", WSAGetLastError());
        WSACleanup();
        return;
    }
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(27900);
    if (g_orig_bind(srv, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        LogInfo("QR2 server bind(127.0.0.1:27900) failed (%d); falling back to inline sendto responder.",
                WSAGetLastError());
        g_qr2ServerBound.store(false);
        g_orig_closesocket(srv);
        WSACleanup();
        return;
    }
    g_qr2ListenSock = srv;
    g_qr2ServerBound.store(true);
    LogInfo("QR2 local responder ready on 127.0.0.1:27900");

    while (g_sb2CapRunning.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        timeval tv{0, 100000};
        int sel = select(0, &rfds, nullptr, nullptr, &tv);
        if (sel <= 0) {
            continue;
        }
        uint8_t buf[2048] = {};
        sockaddr_in from{};
        int fromLen = sizeof(from);
        int n = g_orig_recvfrom(srv, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n <= 0) {
            continue;
        }
        uint8_t msgType = buf[0];
        if (msgType == 0x09 && n == 7) {
            // Keepalive echo from client; ignore to avoid ping-pong loop.
        } else if (n >= 5 && (msgType == 0x09 || msgType == 0x03 || msgType == 0x01 || msgType == 0x08)) {
            uint8_t ack[7] = {0xFE, 0xFD, 0x09, buf[1], buf[2], buf[3], buf[4]};
            g_orig_sendto(srv, reinterpret_cast<const char*>(ack), sizeof(ack), 0,
                          reinterpret_cast<const sockaddr*>(&from), fromLen);
        }
    }

    g_qr2ServerBound.store(false);
    g_qr2ListenSock = INVALID_SOCKET;
    g_orig_closesocket(srv);
    WSACleanup();
}

bool ContainsCaseInsensitive(const char* hay, const char* needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = std::strlen(needle);
    for (size_t i = 0; hay[i]; ++i) {
        if (_strnicmp(hay + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

bool IsGameSpyHost(const char* name) {
    return ContainsCaseInsensitive(name, "gamespy") || ContainsCaseInsensitive(name, "openspy");
}

bool TakeOnlineTraceSlot() {
    int prev = g_onlineTraceBudget.load();
    while (prev > 0) {
        if (g_onlineTraceBudget.compare_exchange_weak(prev, prev - 1)) {
            return true;
        }
    }
    return false;
}

void FormatAddr(const sockaddr* addr, int addrLen, char* outBuf, size_t outSize) {
    if (!addr || addrLen < static_cast<int>(sizeof(sockaddr_in)) || addr->sa_family != AF_INET) {
        _snprintf_s(outBuf, outSize, _TRUNCATE, "<other>");
        return;
    }
    const auto* sin = reinterpret_cast<const sockaddr_in*>(addr);
    char ip[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
    _snprintf_s(outBuf, outSize, _TRUNCATE, "%s:%u", ip, ntohs(sin->sin_port));
}

bool HasActiveGameSession() {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    return !g_gameSockets.empty();
}

bool GetGameSocketPort(SOCKET s, uint16_t* outPort) {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    auto it = g_gameSockets.find(s);
    if (it == g_gameSockets.end()) {
        return false;
    }
    if (outPort) {
        *outPort = it->second;
    }
    return true;
}

bool IsExtraGameSocket(SOCKET s) {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    return g_extraGameSockets.find(s) != g_extraGameSockets.end();
}

bool GetEphemeralQueryPeer(SOCKET s, uint32_t* outIpNet, uint16_t* outPortHost) {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    auto it = g_ephemeralQueryPeers.find(s);
    if (it == g_ephemeralQueryPeers.end()) {
        return false;
    }
    if (outIpNet) *outIpNet = it->second.ipNet;
    if (outPortHost) *outPortHost = it->second.portHost;
    return true;
}

void CheckAndNotifyBoundSockets() {
    bool has23756 = false;
    bool has23757 = false;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        for (const auto& kv : g_gameSockets) {
            if (kv.second == 23756) has23756 = true;
            if (kv.second == 23757) has23757 = true;
        }
    }
    if (has23756 || has23757) {
        SteamBridge::Instance().OnGameSocketsBound(has23756, has23757);
    } else {
        SteamBridge::Instance().OnGameSocketsClosed();
    }
}

void RewriteFromAddressIfInjected(uint16_t boundPortHost, uint32_t ephemIpNet, uint16_t ephemPortHost, sockaddr* from, const int* fromLen) {
    if (!from || !fromLen || *fromLen < static_cast<int>(sizeof(sockaddr_in))) {
        return;
    }
    if (from->sa_family != AF_INET) {
        return;
    }
    auto* sin = reinterpret_cast<sockaddr_in*>(from);
    if (sin->sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
        return;
    }
    uint16_t srcPortHost = ntohs(sin->sin_port);
    if (boundPortHost == 0 && ephemIpNet != 0) {
        uint32_t resolvedIpNet = 0;
        if (SteamBridge::Instance().ResolveInjectorPort(srcPortHost, &resolvedIpNet)) {
            sin->sin_addr.s_addr = resolvedIpNet;
        } else {
            sin->sin_addr.s_addr = ephemIpNet;
        }
        sin->sin_port = htons(ephemPortHost ? ephemPortHost : 23756);
        return;
    }
    uint32_t virtIpNet = 0;
    if (SteamBridge::Instance().ResolveInjectorPort(srcPortHost, &virtIpNet)) {
        sin->sin_addr.s_addr = virtIpNet;
        sin->sin_port = htons(boundPortHost);
    }
}

bool IsVirtualIpNet(uint32_t ipNet) {
    uint32_t ipHost = ntohl(ipNet);
    return (ipHost & 0xFFFF0000u) == 0x0AF00000u; // 10.240.0.0/16
}

// Returns true if the packet was handled/consumed by our bridge and should NOT go to real Winsock.
bool HandleOutgoingGamePacket(SOCKET s, bool isGameSocket, uint16_t boundPortHost, const sockaddr* to, int tolen, const uint8_t* data, int len) {
    if (!data || len <= 0) {
        return false;
    }

    // 0) Host advertisement reply (opcode data[22] == 0x19; data[23] is variable sub-packet length
    //    depending on UTF-16LE room name length — e.g. 0x43 only for 5-char names, 0x4D for 10-char!).
    //    Checked before validating `to` so even `-host` command-line (where FlatOut2.exe 0x004E4B00
    //    leaves `to` uninitialized on stack) still captures and consumes our FO2MP001 probe reply.
    if (isGameSocket && len >= 40 && std::memcmp(data + 10, "FO14", 4) == 0 && data[22] == 0x19) {
        static constexpr uint8_t kProbeToken[8] = {'F', 'O', '2', 'M', 'P', '0', '0', '1'};
        if (std::memcmp(data + 28, kProbeToken, 8) == 0) {
            SteamBridge::Instance().OnHostAdvertisementCaptured(data, len);
            return true;
        }
    }

    if (!to || tolen < static_cast<int>(sizeof(sockaddr_in)) || to->sa_family != AF_INET) {
        return false;
    }

    const auto* sin = reinterpret_cast<const sockaddr_in*>(to);
    uint32_t destIpNet = sin->sin_addr.s_addr;
    uint32_t destIpHost = ntohl(destIpNet);
    uint16_t destPortHost = ntohs(sin->sin_port);

    // 1) Virtual peer 10.240.x.x on ANY socket
    if (IsVirtualIpNet(destIpNet)) {
        uint16_t localPort = 0;
        if (!isGameSocket) {
            if (g_orig_getsockname) {
                sockaddr_in localAddr{};
                int localLen = sizeof(localAddr);
                if (g_orig_getsockname(s, reinterpret_cast<sockaddr*>(&localAddr), &localLen) == 0 &&
                    localAddr.sin_family == AF_INET) {
                    localPort = ntohs(localAddr.sin_port);
                }
            }
            if (localPort == 0 && g_orig_bind && g_orig_getsockname) {
                sockaddr_in bindAddr{};
                bindAddr.sin_family = AF_INET;
                bindAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                bindAddr.sin_port = 0;
                if (g_orig_bind(s, reinterpret_cast<const sockaddr*>(&bindAddr), sizeof(bindAddr)) == 0) {
                    sockaddr_in boundAddr{};
                    int boundLen = sizeof(boundAddr);
                    if (g_orig_getsockname(s, reinterpret_cast<sockaddr*>(&boundAddr), &boundLen) == 0 &&
                        boundAddr.sin_family == AF_INET) {
                        localPort = ntohs(boundAddr.sin_port);
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                g_ephemeralQueryPeers[s] = VirtualDest{destIpNet, destPortHost};
            }
        }

        // 1a) Host self-check querying its own virtual IP -> forward straight to local loopback socket
        if (SteamBridge::Instance().IsSelfVirtualIp(destIpNet)) {
            sockaddr_in selfDest{};
            selfDest.sin_family = AF_INET;
            selfDest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            selfDest.sin_port = htons(destPortHost);
            if (g_orig_sendto) {
                g_orig_sendto(s, reinterpret_cast<const char*>(data), len, 0,
                              reinterpret_cast<const sockaddr*>(&selfDest), sizeof(selfDest));
            }
            return true;
        }

        // 1b) Client GameSpy QR2 probe (FE FD 00 ...) -> reply immediately from cached Steam lobby metadata
        if (!isGameSocket && localPort != 0 && len >= 8 &&
            data[0] == 0xFE && data[1] == 0xFD && data[2] == 0x00) {
            auto qr2Reply = BuildLocalQr2Reply(destIpNet, data, len);
            if (!qr2Reply.empty()) {
                SOCKET replySock = INVALID_SOCKET;
                {
                    std::lock_guard<std::mutex> lock(g_stateMutex);
                    if (g_qr2ClientReplySock == INVALID_SOCKET) {
                        g_qr2ClientReplySock = CreateLoopbackSenderSocket(nullptr);
                    }
                    replySock = g_qr2ClientReplySock;
                }
                if (replySock != INVALID_SOCKET &&
                    RawSendLoopback(replySock, localPort, qr2Reply.data(), static_cast<int>(qr2Reply.size()))) {
                    return true;
                }
            }
        }

        if (!isGameSocket && localPort != 0) {
            SteamBridge::Instance().RegisterEphemeralRoute(destIpNet, destPortHost, localPort, data, len);
        }
        SteamBridge::Instance().SendToVirtualIp(destIpNet, destPortHost, data, len);
        return true;
    }

    // 1b) GameSpy QR2 heartbeats & available checks to local responder (127.0.0.1:27900).
    // Always reply inline from an ephemeral loopback socket without binding fixed port 27900,
    // avoiding SO_REUSEADDR hijacking and port-conflict timeouts on Windows.
    if (destIpHost == INADDR_LOOPBACK && destPortHost == 27900) {
        SteamBridge::Instance().OnHostQr2Heartbeat(data, len);
        if (len >= 5) {
            uint8_t msgType = data[0];
            bool isKeepaliveEcho = (msgType == 0x09 && len == 7);
            if (!isKeepaliveEcho && (msgType == 0x09 || msgType == 0x03 || msgType == 0x01 || msgType == 0x08)) {
                uint16_t qrLocalPort = 0;
                sockaddr_in bound{};
                int boundLen = sizeof(bound);
                if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0) {
                    qrLocalPort = ntohs(bound.sin_port);
                }
                if (qrLocalPort == 0 && g_orig_bind) {
                    sockaddr_in anyAddr{};
                    anyAddr.sin_family = AF_INET;
                    anyAddr.sin_addr.s_addr = htonl(INADDR_ANY);
                    anyAddr.sin_port = 0;
                    g_orig_bind(s, reinterpret_cast<const sockaddr*>(&anyAddr), sizeof(anyAddr));
                    boundLen = sizeof(bound);
                    if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0) {
                        qrLocalPort = ntohs(bound.sin_port);
                    }
                }
                static std::atomic<int> s_qr2LogBudget{5};
                if (qrLocalPort != 0) {
                    SOCKET replySock = INVALID_SOCKET;
                    {
                        std::lock_guard<std::mutex> lock(g_stateMutex);
                        if (g_qr2MasterReplySock == INVALID_SOCKET) {
                            uint16_t masterPort = 0;
                            g_qr2MasterReplySock = CreateLoopbackSenderSocket(&masterPort);
                            g_qr2MasterReplyPortHost.store(masterPort);
                        }
                        replySock = g_qr2MasterReplySock;
                    }
                    if (replySock != INVALID_SOCKET) {
                        uint8_t ack[7] = {0xFE, 0xFD, 0x09, data[1], data[2], data[3], data[4]};
                        if (!RawSendLoopback(replySock, qrLocalPort, ack, sizeof(ack))) {
                            if (s_qr2LogBudget.fetch_sub(1) > 0) {
                                LogInfo("QR2 inline ACK FAILED to 127.0.0.1:%u (msg=0x%02X err=%d)",
                                        static_cast<unsigned>(qrLocalPort), msgType, WSAGetLastError());
                            }
                        } else {
                            static std::atomic<bool> s_qr2AckLogged{false};
                            if (!s_qr2AckLogged.exchange(true)) {
                                LogInfo("QR2 inline ACK sent to 127.0.0.1:%u (msg=0x%02X)",
                                        static_cast<unsigned>(qrLocalPort), msgType);
                            }
                        }
                    } else if (s_qr2LogBudget.fetch_sub(1) > 0) {
                        LogInfo("QR2 inline reply socket creation failed (err=%d)", WSAGetLastError());
                    }
                } else if (s_qr2LogBudget.fetch_sub(1) > 0) {
                    LogInfo("QR2 inline responder could not determine local port (msg=0x%02X err=%d)",
                            msgType, WSAGetLastError());
                }
            }
        }
        return true;
    }

    if (!isGameSocket) {
        return false;
    }

    // 2) Broadcast 255.255.255.255
    if (destIpHost == 0xFFFFFFFFu) {
        if (destPortHost == 23757 && len == 36 && std::memcmp(data + 10, "FO14", 4) == 0) {
            // Client discovery query (opcode 0x18, fixed sub-length 0x0C)
            if (data[22] == 0x18 && data[23] == 0x0C) {
                SteamBridge::Instance().OnClientDiscoveryQuery(data + 28);
                return false;
            }
        }

        SteamBridge::Instance().BroadcastToLobbyPeers(destPortHost, data, len);
        return false;
    }

    return false;
}

SOCKET WSAAPI Hook_WSASocketW(int af, int type, int protocol, LPWSAPROTOCOL_INFOW lpProtocolInfo, GROUP g, DWORD dwFlags) {
    return g_orig_WSASocketW(af, type, protocol, lpProtocolInfo, g, dwFlags);
}

int WSAAPI Hook_bind(SOCKET s, const sockaddr* name, int namelen) {
    int ret = g_orig_bind(s, name, namelen);
    int err = WSAGetLastError();
    if (ret == 0 && name && namelen >= static_cast<int>(sizeof(sockaddr_in)) && name->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(name);
        uint16_t port = ntohs(sin->sin_port);
        if (port == 23756 || port == 23757) {
            {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                g_gameSockets[s] = port;
            }
            // 15-slot races deliver ~2x more car-state packets via loopback injection;
            // enlarge buffers so bursts are never silently dropped by the default 64 KB.
            int bufSize = 1024 * 1024;
            setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
            setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
            char addrStr[64] = {};
            FormatAddr(name, namelen, addrStr, sizeof(addrStr));
            LogInfo("Game socket bound: s=0x%p port=%u addr=%s", reinterpret_cast<void*>(s), port, addrStr);
            CheckAndNotifyBoundSockets();
        } else if (port != 0 && TakeOnlineTraceSlot()) {
            char addrStr[64] = {};
            FormatAddr(name, namelen, addrStr, sizeof(addrStr));
            LogInfo("Other socket bound: s=0x%p port=%u addr=%s", reinterpret_cast<void*>(s), port, addrStr);
        }
    }
    WSASetLastError(err);
    return ret;
}

int WSAAPI Hook_connect(SOCKET s, const sockaddr* name, int namelen) {
    if (name && namelen >= static_cast<int>(sizeof(sockaddr_in)) && name->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(name);
        if (IsVirtualIpNet(sin->sin_addr.s_addr)) {
            uint16_t port = ntohs(sin->sin_port);
            {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                g_connectedVirtual[s] = VirtualDest{sin->sin_addr.s_addr, port};
            }
            char addrStr[64] = {};
            FormatAddr(name, namelen, addrStr, sizeof(addrStr));
            LogInfo("Virtual connect(s=0x%p -> %s) intercepted.", reinterpret_cast<void*>(s), addrStr);
            WSASetLastError(0);
            return 0;
        }
        if (sin->sin_addr.s_addr == htonl(INADDR_LOOPBACK) && ntohs(sin->sin_port) == 28910) {
            uint16_t boundPort = g_sb2BoundPort.load();
            if (boundPort != 0 && boundPort != 28910) {
                sockaddr_in redirected = *sin;
                redirected.sin_port = htons(boundPort);
                return g_orig_connect(s, reinterpret_cast<const sockaddr*>(&redirected), sizeof(redirected));
            }
        }
    }
    return g_orig_connect(s, name, namelen);
}

int WSAAPI Hook_WSAConnect(SOCKET s, const sockaddr* name, int namelen, LPWSABUF lpCallerData, LPWSABUF lpCalleeData, LPQOS lpSQOS, LPQOS lpGQOS) {
    if (name && namelen >= static_cast<int>(sizeof(sockaddr_in)) && name->sa_family == AF_INET) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(name);
        if (IsVirtualIpNet(sin->sin_addr.s_addr)) {
            uint16_t port = ntohs(sin->sin_port);
            {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                g_connectedVirtual[s] = VirtualDest{sin->sin_addr.s_addr, port};
            }
            char addrStr[64] = {};
            FormatAddr(name, namelen, addrStr, sizeof(addrStr));
            LogInfo("Virtual WSAConnect(s=0x%p -> %s) intercepted.", reinterpret_cast<void*>(s), addrStr);
            WSASetLastError(0);
            return 0;
        }
    }
    return g_orig_WSAConnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);
}

hostent* WSAAPI Hook_gethostbyname(const char* name) {
    if (name && IsGameSpyHost(name)) {
        if (TakeOnlineTraceSlot()) {
            LogInfo("OnlineDNS gethostbyname(\"%s\") -> stubbed 127.0.0.1", name);
        }
        thread_local HOSTENT tlHost{};
        thread_local char tlName[256] = {};
        thread_local char* tlAliases[1] = {nullptr};
        thread_local uint32_t tlAddrNet = 0;
        thread_local char* tlAddrList[2] = {nullptr, nullptr};

        _snprintf_s(tlName, sizeof(tlName), _TRUNCATE, "%s", name);
        tlAddrNet = htonl(INADDR_LOOPBACK);
        tlAddrList[0] = reinterpret_cast<char*>(&tlAddrNet);
        tlAddrList[1] = nullptr;

        tlHost.h_name = tlName;
        tlHost.h_aliases = tlAliases;
        tlHost.h_addrtype = AF_INET;
        tlHost.h_length = 4;
        tlHost.h_addr_list = tlAddrList;
        WSASetLastError(0);
        return &tlHost;
    }
    return g_orig_gethostbyname(name);
}

int WSAAPI Hook_getaddrinfo(PCSTR pNodeName, PCSTR pServiceName, const ADDRINFOA* pHints, PADDRINFOA* ppResult) {
    if (pNodeName && IsGameSpyHost(pNodeName)) {
        if (TakeOnlineTraceSlot()) {
            LogInfo("OnlineDNS getaddrinfo(\"%s\", \"%s\") -> stubbed 127.0.0.1",
                    pNodeName, pServiceName ? pServiceName : "");
        }
        return g_orig_getaddrinfo("127.0.0.1", pServiceName, pHints, ppResult);
    }
    return g_orig_getaddrinfo(pNodeName, pServiceName, pHints, ppResult);
}

HANDLE WSAAPI Hook_WSAAsyncGetHostByName(HWND hWnd, u_int wMsg, const char* name, char* buf, int buflen) {
    if (name && IsGameSpyHost(name)) {
        size_t nameLen = std::strlen(name) + 1;
        size_t needed = sizeof(HOSTENT) + sizeof(char*) * 3 + sizeof(uint32_t) + nameLen;
        if (buf && buflen >= static_cast<int>(needed)) {
            std::memset(buf, 0, static_cast<size_t>(buflen));
            auto* he = reinterpret_cast<HOSTENT*>(buf);
            char* cursor = buf + sizeof(HOSTENT);

            auto** aliases = reinterpret_cast<char**>(cursor);
            aliases[0] = nullptr;
            cursor += sizeof(char*);

            auto** addrList = reinterpret_cast<char**>(cursor);
            cursor += sizeof(char*) * 2;

            auto* addrNet = reinterpret_cast<uint32_t*>(cursor);
            *addrNet = htonl(INADDR_LOOPBACK);
            cursor += sizeof(uint32_t);

            std::memcpy(cursor, name, nameLen);

            addrList[0] = reinterpret_cast<char*>(addrNet);
            addrList[1] = nullptr;

            he->h_name = cursor;
            he->h_aliases = aliases;
            he->h_addrtype = AF_INET;
            he->h_length = 4;
            he->h_addr_list = addrList;

            uint32_t seq = g_asyncHandleSeq.fetch_add(1);
            HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(0xF0200000u + seq));
            if (TakeOnlineTraceSlot()) {
                LogInfo("OnlineDNS WSAAsyncGetHostByName(\"%s\") -> stubbed 127.0.0.1 (h=0x%p)", name, h);
            }
            PostMessageA(hWnd, wMsg, reinterpret_cast<WPARAM>(h), WSAMAKEASYNCREPLY(needed, 0));
            WSASetLastError(0);
            return h;
        }
    }
    return g_orig_WSAAsyncGetHostByName(hWnd, wMsg, name, buf, buflen);
}

int WSAAPI Hook_closesocket(SOCKET s) {
    bool wasGame = false;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_connectedVirtual.erase(s);
        g_ephemeralQueryPeers.erase(s);
        g_extraGameSockets.erase(s);
        auto it = g_gameSockets.find(s);
        if (it != g_gameSockets.end()) {
            LogInfo("Game socket closed: s=0x%p port=%u", reinterpret_cast<void*>(s), it->second);
            g_gameSockets.erase(it);
            wasGame = true;
        }
    }
    int ret = g_orig_closesocket(s);
    int err = WSAGetLastError();
    if (wasGame) {
        CheckAndNotifyBoundSockets();
    }
    WSASetLastError(err);
    return ret;
}

int WSAAPI Hook_sendto(SOCKET s, const char* buf, int len, int flags, const sockaddr* to, int tolen) {
    uint16_t boundPort = 0;
    bool isGame = GetGameSocketPort(s, &boundPort);
    if (HandleOutgoingGamePacket(s, isGame, boundPort, to, tolen, reinterpret_cast<const uint8_t*>(buf), len)) {
        WSASetLastError(0);
        return len;
    }
    return g_orig_sendto(s, buf, len, flags, to, tolen);
}

int WSAAPI Hook_WSASendTo(
    SOCKET s,
    LPWSABUF lpBuffers,
    DWORD dwBufferCount,
    LPDWORD lpNumberOfBytesSent,
    DWORD dwFlags,
    const sockaddr* lpTo,
    int iTolen,
    LPWSAOVERLAPPED lpOverlapped,
    LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine) {
    uint16_t boundPort = 0;
    bool isGame = GetGameSocketPort(s, &boundPort);
    if (lpBuffers && dwBufferCount > 0 && lpTo) {
        DWORD totalLen = 0;
        for (DWORD i = 0; i < dwBufferCount; ++i) {
            totalLen += lpBuffers[i].len;
        }
        bool consumed = false;
        if (dwBufferCount == 1) {
            consumed = HandleOutgoingGamePacket(
                s, isGame, boundPort, lpTo, iTolen,
                reinterpret_cast<const uint8_t*>(lpBuffers[0].buf),
                static_cast<int>(lpBuffers[0].len));
        } else if (totalLen > 0 && totalLen <= 65536) {
            std::vector<uint8_t> combined;
            combined.reserve(totalLen);
            for (DWORD i = 0; i < dwBufferCount; ++i) {
                const auto* p = reinterpret_cast<const uint8_t*>(lpBuffers[i].buf);
                combined.insert(combined.end(), p, p + lpBuffers[i].len);
            }
            consumed = HandleOutgoingGamePacket(
                s, isGame, boundPort, lpTo, iTolen,
                combined.data(), static_cast<int>(combined.size()));
        }

        if (consumed) {
            if (lpNumberOfBytesSent) {
                *lpNumberOfBytesSent = totalLen;
            }
            if (lpOverlapped) {
                lpOverlapped->Internal = 0;
                lpOverlapped->InternalHigh = totalLen;
                if (lpOverlapped->hEvent) {
                    SetEvent(lpOverlapped->hEvent);
                }
            }
            WSASetLastError(0);
            return 0;
        }
    }
    return g_orig_WSASendTo(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags, lpTo, iTolen, lpOverlapped, lpCompletionRoutine);
}

int WSAAPI Hook_send(SOCKET s, const char* buf, int len, int flags) {
    VirtualDest vdest{};
    bool isVirt = false;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        auto it = g_connectedVirtual.find(s);
        if (it != g_connectedVirtual.end()) {
            vdest = it->second;
            isVirt = true;
        }
    }
    if (isVirt && buf && len > 0) {
        SteamBridge::Instance().SendToVirtualIp(vdest.ipNet, vdest.portHost, reinterpret_cast<const uint8_t*>(buf), len);
        WSASetLastError(0);
        return len;
    }
    return g_orig_send(s, buf, len, flags);
}

int WSAAPI Hook_WSASend(
    SOCKET s,
    LPWSABUF lpBuffers,
    DWORD dwBufferCount,
    LPDWORD lpNumberOfBytesSent,
    DWORD dwFlags,
    LPWSAOVERLAPPED lpOverlapped,
    LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine) {
    VirtualDest vdest{};
    bool isVirt = false;
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        auto it = g_connectedVirtual.find(s);
        if (it != g_connectedVirtual.end()) {
            vdest = it->second;
            isVirt = true;
        }
    }
    if (isVirt && lpBuffers && dwBufferCount > 0) {
        std::vector<uint8_t> combined;
        for (DWORD i = 0; i < dwBufferCount; ++i) {
            const auto* p = reinterpret_cast<const uint8_t*>(lpBuffers[i].buf);
            combined.insert(combined.end(), p, p + lpBuffers[i].len);
        }
        if (!combined.empty()) {
            SteamBridge::Instance().SendToVirtualIp(vdest.ipNet, vdest.portHost, combined.data(), static_cast<int>(combined.size()));
        }
        if (lpNumberOfBytesSent) {
            *lpNumberOfBytesSent = static_cast<DWORD>(combined.size());
        }
        if (lpOverlapped) {
            lpOverlapped->Internal = 0;
            lpOverlapped->InternalHigh = static_cast<ULONG_PTR>(combined.size());
            if (lpOverlapped->hEvent) {
                SetEvent(lpOverlapped->hEvent);
            }
        }
        WSASetLastError(0);
        return 0;
    }
    return g_orig_WSASend(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags, lpOverlapped, lpCompletionRoutine);
}

int WSAAPI Hook_recvfrom(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
    int ret = g_orig_recvfrom(s, buf, len, flags, from, fromlen);
    int err = WSAGetLastError();
    if (ret > 0) {
        uint16_t boundPort = 0;
        uint32_t ephemIpNet = 0;
        uint16_t ephemPortHost = 0;
        if (GetGameSocketPort(s, &boundPort)) {
            RewriteFromAddressIfInjected(boundPort, 0, 0, from, fromlen);
        } else if (GetEphemeralQueryPeer(s, &ephemIpNet, &ephemPortHost)) {
            RewriteFromAddressIfInjected(0, ephemIpNet, ephemPortHost, from, fromlen);
        } else if (from && fromlen && *fromlen >= static_cast<int>(sizeof(sockaddr_in)) &&
                   from->sa_family == AF_INET) {
            auto* sin = reinterpret_cast<sockaddr_in*>(from);
            uint16_t masterPort = g_qr2MasterReplyPortHost.load();
            if (masterPort != 0 &&
                sin->sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
                ntohs(sin->sin_port) == masterPort) {
                // GSIACAvailableCheck (0x005E4F4D) verifies from.sin_port == htons(27900)
                sin->sin_port = htons(27900);
            }
        }
    }
    WSASetLastError(err);
    return ret;
}

int WSAAPI Hook_WSARecvFrom(
    SOCKET s,
    LPWSABUF lpBuffers,
    DWORD dwBufferCount,
    LPDWORD lpNumberOfBytesRecvd,
    LPDWORD lpFlags,
    sockaddr* lpFrom,
    LPINT lpFromlen,
    LPWSAOVERLAPPED lpOverlapped,
    LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine) {
    int ret = g_orig_WSARecvFrom(s, lpBuffers, dwBufferCount, lpNumberOfBytesRecvd, lpFlags, lpFrom, lpFromlen, lpOverlapped, lpCompletionRoutine);
    int err = WSAGetLastError();
    uint16_t boundPort = 0;
    uint32_t ephemIpNet = 0;
    uint16_t ephemPortHost = 0;
    bool isGame = GetGameSocketPort(s, &boundPort);
    bool isEphem = !isGame && GetEphemeralQueryPeer(s, &ephemIpNet, &ephemPortHost);
    if (isGame || isEphem) {
        if (ret == 0 && (!lpNumberOfBytesRecvd || *lpNumberOfBytesRecvd > 0)) {
            RewriteFromAddressIfInjected(boundPort, ephemIpNet, ephemPortHost, lpFrom, lpFromlen);
        } else if (ret == SOCKET_ERROR && err == WSA_IO_PENDING && lpOverlapped && lpBuffers && dwBufferCount > 0) {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            g_pendingRecvs[lpOverlapped] = PendingRecv{s, lpBuffers[0].buf, lpFrom, lpFromlen};
        }
    }
    WSASetLastError(err);
    return ret;
}

BOOL WSAAPI Hook_WSAGetOverlappedResult(
    SOCKET s,
    LPWSAOVERLAPPED lpOverlapped,
    LPDWORD lpcbTransfer,
    BOOL fWait,
    LPDWORD lpdwFlags) {
    BOOL ok = g_orig_WSAGetOverlappedResult(s, lpOverlapped, lpcbTransfer, fWait, lpdwFlags);
    int err = WSAGetLastError();
    if (lpOverlapped) {
        PendingRecv info{};
        bool found = false;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            auto it = g_pendingRecvs.find(lpOverlapped);
            if (it != g_pendingRecvs.end()) {
                info = it->second;
                g_pendingRecvs.erase(it);
                found = true;
            }
        }
        if (found && ok && lpcbTransfer && *lpcbTransfer > 0) {
            uint16_t boundPort = 0;
            uint32_t ephemIpNet = 0;
            uint16_t ephemPortHost = 0;
            if (GetGameSocketPort(s, &boundPort)) {
                RewriteFromAddressIfInjected(boundPort, 0, 0, info.from, info.fromLen);
            } else if (GetEphemeralQueryPeer(s, &ephemIpNet, &ephemPortHost)) {
                RewriteFromAddressIfInjected(0, ephemIpNet, ephemPortHost, info.from, info.fromLen);
            }
        }
    }
    WSASetLastError(err);
    return ok;
}

template <typename FnPtr>
bool CreateWsHook(const char* procName, FnPtr detour, FnPtr* orig) {
    MH_STATUS st = MH_CreateHookApi(L"ws2_32.dll", procName,
                                    reinterpret_cast<LPVOID>(detour),
                                    reinterpret_cast<LPVOID*>(orig));
    if (st != MH_OK) {
        LogInfo("MH_CreateHookApi(ws2_32.dll!%s) failed: %d", procName, static_cast<int>(st));
        return false;
    }
    return true;
}

} // namespace

bool InstallWinsockHooks() {
    if (g_hooksInstalled.load()) {
        return true;
    }

    if (!LoadLibraryW(L"ws2_32.dll")) {
        LogInfo("Failed to load ws2_32.dll: %lu", GetLastError());
        return false;
    }

    HMODULE wsMod = GetModuleHandleW(L"ws2_32.dll");
    g_orig_socket = reinterpret_cast<fn_socket_t>(GetProcAddress(wsMod, "socket"));
    g_orig_getsockname = reinterpret_cast<fn_getsockname_t>(GetProcAddress(wsMod, "getsockname"));

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        LogInfo("MH_Initialize failed: %d", static_cast<int>(st));
        return false;
    }

    bool ok = true;
    ok &= CreateWsHook("WSASocketW", &Hook_WSASocketW, &g_orig_WSASocketW);
    ok &= CreateWsHook("bind", &Hook_bind, &g_orig_bind);
    ok &= CreateWsHook("connect", &Hook_connect, &g_orig_connect);
    ok &= CreateWsHook("WSAConnect", &Hook_WSAConnect, &g_orig_WSAConnect);
    ok &= CreateWsHook("closesocket", &Hook_closesocket, &g_orig_closesocket);
    ok &= CreateWsHook("sendto", &Hook_sendto, &g_orig_sendto);
    ok &= CreateWsHook("recvfrom", &Hook_recvfrom, &g_orig_recvfrom);
    ok &= CreateWsHook("WSASendTo", &Hook_WSASendTo, &g_orig_WSASendTo);
    ok &= CreateWsHook("WSARecvFrom", &Hook_WSARecvFrom, &g_orig_WSARecvFrom);
    ok &= CreateWsHook("WSAGetOverlappedResult", &Hook_WSAGetOverlappedResult, &g_orig_WSAGetOverlappedResult);
    ok &= CreateWsHook("send", &Hook_send, &g_orig_send);
    ok &= CreateWsHook("WSASend", &Hook_WSASend, &g_orig_WSASend);
    ok &= CreateWsHook("gethostbyname", &Hook_gethostbyname, &g_orig_gethostbyname);
    ok &= CreateWsHook("getaddrinfo", &Hook_getaddrinfo, &g_orig_getaddrinfo);
    ok &= CreateWsHook("WSAAsyncGetHostByName", &Hook_WSAAsyncGetHostByName, &g_orig_WSAAsyncGetHostByName);

    st = MH_EnableHook(MH_ALL_HOOKS);
    if (st != MH_OK) {
        LogInfo("MH_EnableHook(MH_ALL_HOOKS) failed: %d", static_cast<int>(st));
        return false;
    }

    g_hooksInstalled.store(true);
    LogInfo("Winsock bridge hooks installed (all_ok=%d).", ok ? 1 : 0);
    g_sb2CapRunning.store(true);
    g_sb2CapThread = std::thread(Sb2CaptureThreadProc);
    LogInfo("QR2 inline responder enabled (no fixed port 27900 bind).");
    return true;
}

void RemoveWinsockHooks() {
    if (!g_hooksInstalled.exchange(false)) {
        return;
    }
    g_sb2CapRunning.store(false);
    if (g_sb2ListenSock != INVALID_SOCKET && g_orig_closesocket) {
        g_orig_closesocket(g_sb2ListenSock);
        g_sb2ListenSock = INVALID_SOCKET;
    }
    if (g_qr2ListenSock != INVALID_SOCKET && g_orig_closesocket) {
        g_orig_closesocket(g_qr2ListenSock);
        g_qr2ListenSock = INVALID_SOCKET;
    }
    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        if (g_qr2ClientReplySock != INVALID_SOCKET && g_orig_closesocket) {
            g_orig_closesocket(g_qr2ClientReplySock);
            g_qr2ClientReplySock = INVALID_SOCKET;
        }
        if (g_qr2MasterReplySock != INVALID_SOCKET && g_orig_closesocket) {
            g_orig_closesocket(g_qr2MasterReplySock);
            g_qr2MasterReplySock = INVALID_SOCKET;
        }
        g_qr2MasterReplyPortHost.store(0);
        g_ephemeralQueryPeers.clear();
    }
    if (g_sb2CapThread.joinable()) {
        g_sb2CapThread.join();
    }
    if (g_qr2Thread.joinable()) {
        g_qr2Thread.join();
    }
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    LogInfo("Winsock bridge hooks removed.");
}

SOCKET CreateLoopbackSenderSocket(uint16_t* outBoundPortHost) {
    if (!g_orig_socket || !g_orig_bind || !g_orig_getsockname || !g_orig_closesocket) {
        return INVALID_SOCKET;
    }
    SOCKET s = g_orig_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (g_orig_bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        g_orig_closesocket(s);
        return INVALID_SOCKET;
    }

    int len = sizeof(addr);
    if (g_orig_getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        g_orig_closesocket(s);
        return INVALID_SOCKET;
    }

    if (outBoundPortHost) {
        *outBoundPortHost = ntohs(addr.sin_port);
    }
    return s;
}

bool RawSendLoopback(SOCKET fromSock, uint16_t destPortHost, const void* data, int len) {
    if (fromSock == INVALID_SOCKET || !g_orig_sendto || !data || len <= 0) {
        return false;
    }
    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dest.sin_port = htons(destPortHost);
    int ret = g_orig_sendto(fromSock, static_cast<const char*>(data), len, 0,
                            reinterpret_cast<const sockaddr*>(&dest), sizeof(dest));
    return ret == len;
}

void CloseRawSocket(SOCKET s) {
    if (s != INVALID_SOCKET && g_orig_closesocket) {
        g_orig_closesocket(s);
    }
}

} // namespace fo2mp
