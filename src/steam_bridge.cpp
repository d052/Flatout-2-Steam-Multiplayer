#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>

#include "steam_bridge.h"
#include "logger.h"
#include "update_checker.h"
#include "winsock_hook.h"

#include <steam/steam_api.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fo2mp {
namespace {

constexpr uint8_t kProbeToken[8] = {'F', 'O', '2', 'M', 'P', '0', '0', '1'};

// Standard 36-byte FlatOut 2 FO14 discovery query with our FO2MP001 token
constexpr uint8_t kProbeQuery[36] = {
    0x22, 0x00, 0x32, 0x0B, 0xD4, 0x97, 0x00, 0x00,
    0x00, 0x00, 0x46, 0x4F, 0x31, 0x34, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x0C,
    0x00, 0x00, 0x14, 0x00, 'F',  'O',  '2',  'M',
    'P',  '0',  '0',  '1'
};

struct ConnEvent {
    HSteamNetConnection conn;
    SteamNetConnectionInfo_t info;
    ESteamNetworkingConnectionState oldState;
};

struct OutgoingPacket {
    uint16_t destPortHost;
    std::vector<uint8_t> payload;
};

struct VirtualPeer {
    uint64_t steamId = 0;
    uint64_t lobbyId = 0;
    uint32_t virtualIpNet = 0;
    uint32_t fo14SessionId = 0;
    SOCKET injectSock = INVALID_SOCKET;
    uint16_t injectPortHost = 0;
    HSteamNetConnection conn = k_HSteamNetConnection_Invalid;
    bool connConnected = false;
    bool remoteClosed = false;
    bool remoteClosedLogged = false;
    int pingMs = -1;
    float quality = -1.0f;
    std::string inGameName;
    std::deque<OutgoingPacket> pendingOutgoing;
    // Traffic diagnostics (reset every stats window)
    uint32_t statTxPkts = 0;
    uint32_t statTxBytes = 0;
    uint32_t statTxMax = 0;
    uint32_t statTxFail = 0;
    uint32_t statRxPkts = 0;
    uint32_t statRxBytes = 0;
    uint32_t statInjectFail = 0;
};

struct CachedLobbyEntry {
    DiscoveredLobbyInfo info;
    std::vector<uint8_t> advBytes;
    std::string pingLocStr;
};

std::mutex g_connEventMutex;
std::deque<ConnEvent> g_connEvents;

void S_CALLTYPE OnConnectionStatusChangedStatic(SteamNetConnectionStatusChangedCallback_t* pInfo) {
    if (!pInfo) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_connEventMutex);
    g_connEvents.push_back(ConnEvent{pInfo->m_hConn, pInfo->m_info, pInfo->m_eOldState});
}

std::string BytesToHex(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xF]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

std::vector<uint8_t> HexToBytes(const char* hex) {
    std::vector<uint8_t> out;
    if (!hex) {
        return out;
    }
    size_t len = std::strlen(hex);
    out.reserve(len / 2);
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (size_t i = 0; i + 1 < len; i += 2) {
        int hi = hexVal(hex[i]);
        int lo = hexVal(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return out;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

// Extract UTF-16LE room name at offset 36 and convert to UTF-8
std::string ExtractRoomNameUtf8(const uint8_t* pkt, size_t len) {
    if (!pkt || len < 40) {
        return "FlatOut 2 Room";
    }
    std::wstring wname;
    for (size_t off = 36; off + 1 < len; off += 2) {
        wchar_t ch = static_cast<wchar_t>(pkt[off] | (pkt[off + 1] << 8));
        if (ch == L'\0') {
            break;
        }
        wname.push_back(ch);
    }
    if (wname.empty()) {
        return "FlatOut 2 Room";
    }
    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), static_cast<int>(wname.size()), nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 0) {
        return "FlatOut 2 Room";
    }
    std::string out(utf8Len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wname.c_str(), static_cast<int>(wname.size()), &out[0], utf8Len, nullptr, nullptr);
    return out;
}

size_t FindAdvRoomNameEnd(const std::vector<uint8_t>& buf) {
    for (size_t off = 36; off + 1 < buf.size(); off += 2) {
        if (buf[off] == 0 && buf[off + 1] == 0) {
            return off + 2;
        }
    }
    return 0;
}

void PatchBitpackedAdvIp(std::vector<uint8_t>& pkt, uint32_t virtualIpNet) {
    size_t nulEnd = FindAdvRoomNameEnd(pkt);
    if (nulEnd != 0 && virtualIpNet != 0 && nulEnd + 13 <= pkt.size()) {
        const size_t off = nulEnd + 8;
        const uint8_t* ipBytes = reinterpret_cast<const uint8_t*>(&virtualIpNet);
        pkt[off + 0] = static_cast<uint8_t>((pkt[off + 0] & 0xF0u) | ((ipBytes[0] >> 4) & 0x0Fu));
        pkt[off + 1] = static_cast<uint8_t>(((ipBytes[0] & 0x0Fu) << 4) | ((ipBytes[1] >> 4) & 0x0Fu));
        pkt[off + 2] = static_cast<uint8_t>(((ipBytes[1] & 0x0Fu) << 4) | ((ipBytes[2] >> 4) & 0x0Fu));
        pkt[off + 3] = static_cast<uint8_t>(((ipBytes[2] & 0x0Fu) << 4) | ((ipBytes[3] >> 4) & 0x0Fu));
        pkt[off + 4] = static_cast<uint8_t>(((ipBytes[3] & 0x0Fu) << 4) | (pkt[off + 4] & 0x0Fu));
    }
}

std::vector<uint8_t> BuildUtf16RoomPrefix(int pingMs, bool inRace) {
    std::vector<uint8_t> out;
    std::string ascii;
    if (pingMs >= 0 && pingMs <= 9999) {
        char prefixAscii[24] = {};
        _snprintf_s(prefixAscii, sizeof(prefixAscii), _TRUNCATE, "[%dms] ", pingMs);
        ascii += prefixAscii;
    }
    if (inRace) {
        ascii += "[IN RACE] ";
    }
    for (char ch : ascii) {
        out.push_back(static_cast<uint8_t>(ch));
        out.push_back(0x00);
    }
    return out;
}

std::vector<uint8_t> BuildUtf16PingPrefix(int pingMs) {
    return BuildUtf16RoomPrefix(pingMs, false);
}

bool HasPingPrefixUtf16(const uint8_t* nameBytes, size_t byteLen) {
    if (!nameBytes || byteLen < 12 || nameBytes[0] != '[' || nameBytes[1] != 0) {
        return false;
    }
    size_t i = 2;
    size_t digits = 0;
    while (i + 1 < byteLen && digits < 4 &&
           nameBytes[i] >= '0' && nameBytes[i] <= '9' && nameBytes[i + 1] == 0) {
        i += 2;
        ++digits;
    }
    return digits > 0 && i + 7 < byteLen &&
           nameBytes[i + 0] == 'm' && nameBytes[i + 1] == 0 &&
           nameBytes[i + 2] == 's' && nameBytes[i + 3] == 0 &&
           nameBytes[i + 4] == ']' && nameBytes[i + 5] == 0 &&
           nameBytes[i + 6] == ' ' && nameBytes[i + 7] == 0;
}

// Patch bytes 28..35 with client's query token, prefix "[XXms] " into UTF-16LE room name,
// and replace the bitpacked big-endian host IP at (nulEnd + 8 bytes + 4 bits) with hostVirtualIpNet.
std::vector<uint8_t> BuildClientDiscoveryPacket(
    const std::vector<uint8_t>& rawAdv,
    const uint8_t token8[8],
    int pingMs,
    bool inRace,
    uint32_t hostVirtualIpNet) {
    if (rawAdv.size() < 40) {
        return {};
    }
    std::vector<uint8_t> pkt = rawAdv;
    std::memcpy(pkt.data() + 28, token8, 8);

    std::vector<uint8_t> prefix = BuildUtf16RoomPrefix(pingMs, inRace);
    if (!prefix.empty() && FindAdvRoomNameEnd(pkt) != 0) {
        const size_t newSubLen = static_cast<size_t>(pkt[23]) + prefix.size();
        if (newSubLen <= 250 && pkt.size() + prefix.size() <= 1024) {
            std::vector<uint8_t> out;
            out.reserve(pkt.size() + prefix.size());
            out.insert(out.end(), pkt.begin(), pkt.begin() + 36);
            out.insert(out.end(), prefix.begin(), prefix.end());
            out.insert(out.end(), pkt.begin() + 36, pkt.end());
            uint16_t payloadLen = static_cast<uint16_t>(out.size() - 2);
            out[0] = static_cast<uint8_t>(payloadLen & 0xFF);
            out[1] = static_cast<uint8_t>((payloadLen >> 8) & 0xFF);
            out[23] = static_cast<uint8_t>(newSubLen);
            pkt = std::move(out);
        }
    }

    PatchBitpackedAdvIp(pkt, hostVirtualIpNet);
    return pkt;
}

uint8_t SubnetForLobby(uint64_t lobbyId) {
    uint64_t mixed = lobbyId ^ (lobbyId >> 8) ^ (lobbyId >> 16);
    return static_cast<uint8_t>(1 + (mixed % 250));
}

uint32_t MakeVirtualIpNet(uint8_t subnet, uint8_t hostSlot) {
    uint32_t ipHost = (10u << 24) | (240u << 16) | (static_cast<uint32_t>(subnet) << 8) | static_cast<uint32_t>(hostSlot);
    return htonl(ipHost);
}

std::string FormatIpNet(uint32_t ipNet) {
    in_addr a{};
    a.s_addr = ipNet;
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return std::string(buf);
}

struct BridgeState {
    std::mutex mutex;
    std::atomic<bool> running{false};
    std::thread worker;

    // Steam interfaces (not owned)
    HMODULE steamMod = nullptr;
    ISteamUser* userIf = nullptr;
    ISteamFriends* friendsIf = nullptr;
    ISteamMatchmaking* mmIf = nullptr;
    ISteamNetworkingSockets* sockIf = nullptr;
    ISteamNetworkingUtils* utilsIf = nullptr;
    ISteamUtils* steamUtilsIf = nullptr;
    uint64_t mySteamId = 0;
    std::string myPersonaName;
    bool relayReady = false;
    std::string myPingLocStr;

    // Game socket lifecycle
    bool has23756 = false;
    bool has23757 = false;
    DWORD socketsBoundAtMs = 0;
    SOCKET probeSock = INVALID_SOCKET;
    uint16_t probePortHost = 0;
    DWORD lastProbeSentMs = 0;

    // Host/Client lobby state
    bool isHosting = false;
    uint64_t currentLobbyId = 0;
    uint64_t pendingJoinLobbyId = 0;
    uint8_t currentSubnet = 1;
    std::vector<uint8_t> hostAdvBytes;
    bool hostAdvDirty = false;
    std::string hostQr2Str;
    bool hostQr2Dirty = false;
    bool hostInRace = false;
    bool hostInRaceDirty = false;
    int hostBotCount = 0;
    bool hostBotCountDirty = false;
    DWORD lastHostSyncMs = 0;

    SteamAPICall_t createLobbyCall = 0;
    SteamAPICall_t joinLobbyCall = 0;
    SteamAPICall_t lobbyListCall = 0;
    std::atomic<bool> lobbyListInFlight{false};

    // NetworkingSockets listen & poll group
    HSteamListenSocket listenSock = k_HSteamListenSocket_Invalid;
    HSteamNetPollGroup pollGroup = k_HSteamNetPollGroup_Invalid;

    // Discovery cache & client query token
    uint8_t lastClientToken[8] = {};
    bool hasClientToken = false;
    DWORD lastDiscoveryQueryMs = 0;
    DWORD lastLobbyRefreshMs = 0;
    DWORD lastLobbyListCompletedMs = 0;
    bool injectOnNextLobbyList = false;
    std::vector<CachedLobbyEntry> discoveredLobbies;

    // Virtual peers & lookups
    std::vector<VirtualPeer> peers;
    std::unordered_map<uint32_t, size_t> ipToPeerIdx;
    std::unordered_map<uint64_t, size_t> steamToPeerIdx;
    std::unordered_map<uint16_t, uint32_t> injectPortToIpNet;
    std::unordered_map<HSteamNetConnection, size_t> connToPeerIdx;

    // Lobby slots (Host assigns slots 1..N)
    std::vector<uint64_t> slotOrder; // index 0 = slot 1 (host), index 1 = slot 2, ...
    std::vector<LobbyPlayerInfo> playersSnapshot;

    // Host ban list (SteamID64 -> display name), persisted to fo2mp_bans.txt
    std::unordered_map<uint64_t, std::string> bannedPeers;
    std::unordered_map<uint64_t, DWORD> lastBanNoticeMs;
    std::deque<std::string> joinNotices;
    std::unordered_map<uint64_t, DWORD> lastJoinNoticeMs;
    std::string disconnectReason;
    uint64_t invitedLobbyId = 0;
    DWORD lastAntiCheatMs = 0;
    DWORD acBaseTickMs = 0;
    uint64_t acBaseWallMs = 0;
    int acSpeedhackStrikes = 0;
    uint64_t acBaselineTextHash = 0;
    uint32_t myFo14SessionId = 0;
    DWORD lastPingSyncMs = 0;
    DWORD lastRttLogMs = 0;
    int packetLogBudget = 40;
    int joinLogCount = 0;
    int nameLogBudget = 20;
};

BridgeState g_state;

void UpdateRichPresenceLocked() {
    if (!g_state.friendsIf) {
        return;
    }
    if (g_state.currentLobbyId == 0) {
        g_state.friendsIf->ClearRichPresence();
        return;
    }
    std::string connectStr = "+connect_lobby " + std::to_string(g_state.currentLobbyId);
    std::string groupStr = std::to_string(g_state.currentLobbyId);
    int members = 1;
    if (g_state.mmIf) {
        int m = g_state.mmIf->GetNumLobbyMembers(CSteamID(g_state.currentLobbyId));
        if (m > 0) members = m;
    }
    g_state.friendsIf->SetRichPresence("connect", connectStr.c_str());
    g_state.friendsIf->SetRichPresence("steam_player_group", groupStr.c_str());
    g_state.friendsIf->SetRichPresence("steam_player_group_size", std::to_string(members).c_str());
    g_state.friendsIf->SetRichPresence("status", g_state.hostInRace ? "FO2MP: Racing online" : "FO2MP: In multiplayer lobby");
}

void HandleIncomingSteamInvite(uint64_t lobbyId) {
    if (lobbyId == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_state.mutex);
    g_state.invitedLobbyId = lobbyId;
    if (g_state.mmIf) {
        g_state.mmIf->RequestLobbyData(CSteamID(lobbyId));
    }
    g_state.disconnectReason = "STEAM INVITE RECEIVED! GO TO ONLINE -> FIND GAME TO JOIN [INVITE] ROOM.";
    LogInfo("SteamBridge: Received Steam invite for lobby %llu", static_cast<unsigned long long>(lobbyId));
}

class LobbyJoinRequestedCb final : public CCallbackBase {
public:
    void Run(void* pvParam) override {
        if (!pvParam) return;
        const auto* ev = static_cast<const GameLobbyJoinRequested_t*>(pvParam);
        HandleIncomingSteamInvite(ev->m_steamIDLobby.ConvertToUint64());
    }
    void Run(void* pvParam, bool, SteamAPICall_t) override { Run(pvParam); }
    int GetCallbackSizeBytes() override { return sizeof(GameLobbyJoinRequested_t); }
};

class RichPresenceJoinRequestedCb final : public CCallbackBase {
public:
    void Run(void* pvParam) override {
        if (!pvParam) return;
        const auto* ev = static_cast<const GameRichPresenceJoinRequested_t*>(pvParam);
        const char* p = std::strstr(ev->m_rgchConnect, "+connect_lobby");
        if (p) {
            p += 14;
            while (*p == ' ' || *p == '\t') ++p;
            uint64_t lid = _strtoui64(p, nullptr, 10);
            if (lid != 0) {
                HandleIncomingSteamInvite(lid);
            }
        }
    }
    void Run(void* pvParam, bool, SteamAPICall_t) override { Run(pvParam); }
    int GetCallbackSizeBytes() override { return sizeof(GameRichPresenceJoinRequested_t); }
};

LobbyJoinRequestedCb g_lobbyInviteCb;
RichPresenceJoinRequestedCb g_rpInviteCb;
bool g_inviteCbsRegistered = false;

void CloseAllPeersLocked() {
    for (auto& p : g_state.peers) {
        if (p.conn != k_HSteamNetConnection_Invalid && g_state.sockIf) {
            g_state.sockIf->CloseConnection(p.conn, 0, "Session ended", false);
            p.conn = k_HSteamNetConnection_Invalid;
        }
        if (p.injectSock != INVALID_SOCKET) {
            CloseRawSocket(p.injectSock);
            p.injectSock = INVALID_SOCKET;
        }
    }
    g_state.peers.clear();
    g_state.ipToPeerIdx.clear();
    g_state.steamToPeerIdx.clear();
    g_state.injectPortToIpNet.clear();
    g_state.connToPeerIdx.clear();
}

void LeaveAndResetSessionLocked() {
    if (g_state.currentLobbyId != 0 && g_state.mmIf) {
        LogInfo("SteamBridge: leaving lobby %llu", static_cast<unsigned long long>(g_state.currentLobbyId));
        g_state.mmIf->LeaveLobby(CSteamID(g_state.currentLobbyId));
    }
    g_state.currentLobbyId = 0;
    UpdateRichPresenceLocked();
    g_state.pendingJoinLobbyId = 0;
    g_state.isHosting = false;
    g_state.createLobbyCall = 0;
    g_state.joinLobbyCall = 0;
    g_state.hostAdvBytes.clear();
    g_state.hostAdvDirty = false;
    g_state.hostQr2Str.clear();
    g_state.hostQr2Dirty = false;
    g_state.hostInRace = false;
    g_state.hostInRaceDirty = false;
    g_state.slotOrder.clear();
    g_state.playersSnapshot.clear();
    g_state.joinNotices.clear();
    g_state.lastJoinNoticeMs.clear();
    g_state.myFo14SessionId = 0;
    g_state.packetLogBudget = 40;
    g_state.joinLogCount = 0;
    g_state.lastRttLogMs = 0;
    g_state.nameLogBudget = 20;

    CloseAllPeersLocked();

    if (g_state.listenSock != k_HSteamListenSocket_Invalid && g_state.sockIf) {
        g_state.sockIf->CloseListenSocket(g_state.listenSock);
        g_state.listenSock = k_HSteamListenSocket_Invalid;
    }
    if (g_state.pollGroup != k_HSteamNetPollGroup_Invalid && g_state.sockIf) {
        g_state.sockIf->DestroyPollGroup(g_state.pollGroup);
        g_state.pollGroup = k_HSteamNetPollGroup_Invalid;
    }
}

constexpr int kP2POptionCount = 7;

void FillP2POptions(SteamNetworkingConfigValue_t opts[kP2POptionCount]) {
    opts[0].SetInt32(k_ESteamNetworkingConfig_SymmetricConnect, 1);
    opts[1].SetInt32(k_ESteamNetworkingConfig_P2P_Transport_ICE_Enable, k_nSteamNetworkingConfig_P2P_Transport_ICE_Enable_All);
    opts[2].SetInt32(k_ESteamNetworkingConfig_P2P_Transport_ICE_Penalty, 0);
    opts[3].SetInt32(k_ESteamNetworkingConfig_P2P_Transport_SDR_Penalty, 10);
    // With 15 cars the host streams ~2x more car-state packets than vanilla 8-player games.
    // Steam's default pacing (SendRateMin = 128 KB/s) queues unreliable packets behind each
    // other, which shows up as delayed/rubber-banding remote cars. Raise the pacing cap; it
    // is only an upper bound on what the game itself produces.
    opts[4].SetInt32(k_ESteamNetworkingConfig_SendRateMin, 1024 * 1024);
    opts[5].SetInt32(k_ESteamNetworkingConfig_SendRateMax, 4 * 1024 * 1024);
    opts[6].SetInt32(k_ESteamNetworkingConfig_SendBufferSize, 2 * 1024 * 1024);
}

bool ContainsUtf16NameRun(const uint8_t* data, int len) {
    if (!data || len < 32 || std::memcmp(data + 10, "FO14", 4) != 0) {
        return false;
    }
    auto isNameChar = [](uint16_t ch) {
        return (ch >= '0' && ch <= '9') ||
               (ch >= 'A' && ch <= 'Z') ||
               (ch >= 'a' && ch <= 'z') ||
               (ch >= 0x0410 && ch <= 0x044F) ||
               ch == 0x0401 || ch == 0x0451 || ch == '_';
    };
    for (int start = 14; start + 8 <= len; ++start) {
        int run = 0;
        for (int p = start; p + 1 < len && run < 4; p += 2) {
            uint16_t ch = static_cast<uint16_t>(data[p]) | (static_cast<uint16_t>(data[p + 1]) << 8);
            if (!isNameChar(ch)) {
                break;
            }
            ++run;
        }
        if (run >= 4) {
            return true;
        }
    }
    return false;
}

bool ShouldLogPacketLocked(const uint8_t* data, int len) {
    if (!data || len <= 0 || g_state.packetLogBudget <= 0) {
        return false;
    }
    if (len == 109 && std::memcmp(data + 10, "FO14", 4) == 0 && (data[21] & 0xBFu) == 0x08 && data[22] == 0x07) {
        if (g_state.joinLogCount >= 2) {
            return false;
        }
        ++g_state.joinLogCount;
    }
    --g_state.packetLogBudget;
    return true;
}

void EnsureP2PListenReadyLocked() {
    if (!g_state.sockIf) {
        return;
    }
    if (g_state.pollGroup == k_HSteamNetPollGroup_Invalid) {
        g_state.pollGroup = g_state.sockIf->CreatePollGroup();
    }
    if (g_state.listenSock == k_HSteamListenSocket_Invalid) {
        SteamNetworkingConfigValue_t opts[kP2POptionCount]{};
        FillP2POptions(opts);
        g_state.listenSock = g_state.sockIf->CreateListenSocketP2P(0, kP2POptionCount, opts);
        LogInfo("SteamBridge: CreateListenSocketP2P(0, ICE+SDR) -> %u", g_state.listenSock);
    }
}

size_t EnsurePeerLocked(uint64_t steamId, uint64_t lobbyId, uint32_t preferredVirtualIpNet) {
    auto it = g_state.steamToPeerIdx.find(steamId);
    if (it != g_state.steamToPeerIdx.end()) {
        size_t idx = it->second;
        if (lobbyId != 0) {
            g_state.peers[idx].lobbyId = lobbyId;
        }
        return idx;
    }

    uint32_t virtIp = preferredVirtualIpNet;
    if (virtIp == 0) {
        uint8_t subnet = SubnetForLobby(lobbyId ? lobbyId : g_state.currentLobbyId);
        for (uint8_t slot = 2; slot < 254; ++slot) {
            uint32_t candidate = MakeVirtualIpNet(subnet, slot);
            if (g_state.ipToPeerIdx.find(candidate) == g_state.ipToPeerIdx.end()) {
                virtIp = candidate;
                break;
            }
        }
    }

    uint16_t injectPort = 0;
    SOCKET injectSock = CreateLoopbackSenderSocket(&injectPort);
    if (injectSock == INVALID_SOCKET) {
        LogInfo("SteamBridge: failed to create loopback injector socket for steamId=%llu",
                static_cast<unsigned long long>(steamId));
    }

    VirtualPeer peer{};
    peer.steamId = steamId;
    peer.lobbyId = lobbyId;
    peer.virtualIpNet = virtIp;
    peer.injectSock = injectSock;
    peer.injectPortHost = injectPort;

    size_t idx = g_state.peers.size();
    g_state.peers.push_back(std::move(peer));
    g_state.steamToPeerIdx[steamId] = idx;
    if (virtIp != 0) {
        g_state.ipToPeerIdx[virtIp] = idx;
    }
    if (injectPort != 0 && virtIp != 0) {
        g_state.injectPortToIpNet[injectPort] = virtIp;
    }

    LogInfo("SteamBridge: mapped peer steamId=%llu -> %s (injectPort=%u)",
            static_cast<unsigned long long>(steamId),
            FormatIpNet(virtIp).c_str(),
            injectPort);
    return idx;
}

void StartConnectToPeerLocked(size_t peerIdx) {
    if (!g_state.sockIf || peerIdx >= g_state.peers.size()) {
        return;
    }
    EnsureP2PListenReadyLocked();
    VirtualPeer& peer = g_state.peers[peerIdx];
    if (peer.conn != k_HSteamNetConnection_Invalid || peer.steamId == 0 || peer.steamId == g_state.mySteamId) {
        return;
    }

    SteamNetworkingIdentity id{};
    id.SetSteamID64(peer.steamId);
    SteamNetworkingConfigValue_t opts[kP2POptionCount]{};
    FillP2POptions(opts);

    HSteamNetConnection conn = g_state.sockIf->ConnectP2P(id, 0, kP2POptionCount, opts);
    if (conn != k_HSteamNetConnection_Invalid) {
        peer.conn = conn;
        peer.connConnected = false;
        g_state.sockIf->SetConnectionUserData(conn, static_cast<int64>(peer.steamId));
        if (g_state.pollGroup != k_HSteamNetPollGroup_Invalid) {
            g_state.sockIf->SetConnectionPollGroup(conn, g_state.pollGroup);
        }
        g_state.connToPeerIdx[conn] = peerIdx;
        LogInfo("SteamBridge: ConnectP2P -> steamId=%llu (conn=%u)",
                static_cast<unsigned long long>(peer.steamId), conn);
    }
}

uint32_t GetMyVirtualIpNetLocked() {
    if (g_state.currentLobbyId == 0) {
        return 0;
    }
    uint8_t subnet = SubnetForLobby(g_state.currentLobbyId);
    if (g_state.isHosting) {
        return MakeVirtualIpNet(subnet, 1);
    }
    if (g_state.mmIf) {
        const char* peersStr = g_state.mmIf->GetLobbyData(CSteamID(g_state.currentLobbyId), "fo2_peers");
        if (peersStr && peersStr[0] != '\0') {
            std::istringstream iss(peersStr);
            std::string token;
            while (std::getline(iss, token, ',')) {
                size_t colon = token.find(':');
                if (colon == std::string::npos) continue;
                int slot = std::atoi(token.substr(0, colon).c_str());
                uint64_t sid = _strtoui64(token.substr(colon + 1).c_str(), nullptr, 10);
                if (sid == g_state.mySteamId && slot >= 1 && slot < 254) {
                    return MakeVirtualIpNet(subnet, static_cast<uint8_t>(slot));
                }
            }
        }
    }
    return 0;
}

uint32_t ResolveIpForFo14SidLocked(uint32_t sid4, uint8_t slotHint, bool isIncoming, const VirtualPeer* remotePeer) {
    if (sid4 == 0) {
        return 0;
    }
    if (g_state.myFo14SessionId != 0 && sid4 == g_state.myFo14SessionId) {
        return GetMyVirtualIpNetLocked();
    }
    for (const auto& p : g_state.peers) {
        if (p.fo14SessionId == sid4 && p.virtualIpNet != 0) {
            return p.virtualIpNet;
        }
    }
    if (slotHint == 1 && g_state.currentLobbyId != 0) {
        uint32_t hostVirtIp = MakeVirtualIpNet(SubnetForLobby(g_state.currentLobbyId), 1);
        if ((!isIncoming && g_state.isHosting) ||
            (isIncoming && remotePeer && remotePeer->virtualIpNet == hostVirtIp)) {
            return hostVirtIp;
        }
    }
    return 0;
}

bool ReadShiftedBytes(const std::vector<uint8_t>& pkt, size_t byteOff, uint8_t sh, size_t count, std::vector<uint8_t>& out) {
    if (sh >= 8 || byteOff + count + (sh ? 1 : 0) > pkt.size()) {
        return false;
    }
    out.resize(count);
    if (sh == 0) {
        std::memcpy(out.data(), pkt.data() + byteOff, count);
        return true;
    }
    for (size_t k = 0; k < count; ++k) {
        out[k] = static_cast<uint8_t>((pkt[byteOff + k] << sh) | (pkt[byteOff + k + 1] >> (8 - sh)));
    }
    return true;
}

void WriteShiftedBytes(std::vector<uint8_t>& pkt, size_t byteOff, uint8_t sh, const uint8_t* data, size_t count) {
    if (!data || count == 0 || sh >= 8 || byteOff + count + (sh ? 1 : 0) > pkt.size()) {
        return;
    }
    if (sh == 0) {
        std::memcpy(pkt.data() + byteOff, data, count);
        return;
    }
    uint8_t topMask = static_cast<uint8_t>(0xFFu << (8 - sh));
    uint8_t botMask = static_cast<uint8_t>((1u << (8 - sh)) - 1u);
    pkt[byteOff] = static_cast<uint8_t>((pkt[byteOff] & topMask) | (data[0] >> sh));
    for (size_t k = 1; k < count; ++k) {
        pkt[byteOff + k] = static_cast<uint8_t>((data[k - 1] << (8 - sh)) | (data[k] >> sh));
    }
    pkt[byteOff + count] = static_cast<uint8_t>((data[count - 1] << (8 - sh)) | (pkt[byteOff + count] & botMask));
}

void InsertShiftedBytes(std::vector<uint8_t>& pkt, size_t byteOff, uint8_t sh, const std::vector<uint8_t>& ins) {
    if (ins.empty() || sh >= 8 || byteOff > pkt.size()) {
        return;
    }
    if (sh == 0) {
        pkt.insert(pkt.begin() + static_cast<ptrdiff_t>(byteOff), ins.begin(), ins.end());
        return;
    }
    if (byteOff == pkt.size()) {
        return;
    }
    uint8_t orig = pkt[byteOff];
    uint8_t topMask = static_cast<uint8_t>(0xFFu << (8 - sh));
    uint8_t botMask = static_cast<uint8_t>((1u << (8 - sh)) - 1u);
    std::vector<uint8_t> rep(ins.size() + 1);
    rep[0] = static_cast<uint8_t>((orig & topMask) | (ins[0] >> sh));
    for (size_t k = 1; k < ins.size(); ++k) {
        rep[k] = static_cast<uint8_t>((ins[k - 1] << (8 - sh)) | (ins[k] >> sh));
    }
    rep[ins.size()] = static_cast<uint8_t>((ins.back() << (8 - sh)) | (orig & botMask));
    pkt[byteOff] = rep[0];
    pkt.insert(pkt.begin() + static_cast<ptrdiff_t>(byteOff + 1), rep.begin() + 1, rep.end());
}

bool ValidateUtf16ShiftedName(const std::vector<uint8_t>& pkt, size_t startByte, uint8_t sh, size_t endLimit, size_t* outNameBytes) {
    if (sh >= 8 || endLimit > pkt.size() || startByte + 4 + (sh ? 1 : 0) > endLimit) {
        return false;
    }
    size_t maxBytes = endLimit - startByte - (sh ? 1 : 0);
    std::vector<uint8_t> buf;
    if (!ReadShiftedBytes(pkt, startByte, sh, maxBytes, buf)) {
        return false;
    }
    size_t nulOff = 0;
    for (size_t p = 0; p + 1 < buf.size(); p += 2) {
        uint16_t ch = static_cast<uint16_t>(buf[p]) | (static_cast<uint16_t>(buf[p + 1]) << 8);
        if (ch == 0) {
            nulOff = p;
            break;
        }
        if (ch < 0x20) {
            return false;
        }
    }
    if (nulOff == 0 || HasPingPrefixUtf16(buf.data(), nulOff)) {
        return false;
    }
    if (outNameBytes) {
        *outNameBytes = nulOff;
    }
    return true;
}

std::vector<uint8_t> GetHostNameUtf16LeLocked(uint64_t lobbyId) {
    std::string utf8;
    for (const auto& e : g_state.discoveredLobbies) {
        if (e.info.lobbyId == lobbyId && !e.info.roomName.empty()) {
            utf8 = e.info.roomName;
            break;
        }
    }
    if (utf8.empty()) {
        return {};
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0 || wlen > 30) {
        return {};
    }
    std::vector<wchar_t> wbuf(static_cast<size_t>(wlen));
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wbuf.data(), wlen);
    std::vector<uint8_t> out(static_cast<size_t>(wlen) * 2);
    for (int i = 0; i < wlen; ++i) {
        uint16_t ch = static_cast<uint16_t>(wbuf[static_cast<size_t>(i)]);
        out[static_cast<size_t>(i) * 2 + 0] = static_cast<uint8_t>(ch & 0xFF);
        out[static_cast<size_t>(i) * 2 + 1] = static_cast<uint8_t>((ch >> 8) & 0xFF);
    }
    return out;
}

// Mask private/virtual adapter IPs inside FO14 packets so peers only exchange 10.240.x.x addresses:
// - 0x08 0x07 Join packet: IP slots 1..4 at bytes 28..43, port slots 1..4 at bytes 44..51
// - 0x13 0x21 Peer record: 34 bytes with [13 21 slot 00 00 00 sid4 ip1..4(16B) port1..4(8B)]
// - 0x1C prop 5 Host session record (bit-shifted by 1): IP slots at +12..27, port slots at +28..35
void SanitizeFo14PacketLocked(std::vector<uint8_t>& pkt, uint16_t destPortHost, bool isIncoming, VirtualPeer* remotePeer) {
    if (destPortHost != 23756 || pkt.size() < 24 || std::memcmp(pkt.data() + 10, "FO14", 4) != 0) {
        return;
    }

    uint32_t srcSid = 0;
    uint32_t dstSid = 0;
    std::memcpy(&srcSid, pkt.data() + 2, 4);
    std::memcpy(&dstSid, pkt.data() + 6, 4);

    if (!isIncoming) {
        if (srcSid != 0) {
            g_state.myFo14SessionId = srcSid;
        }
    } else if (remotePeer != nullptr) {
        if (srcSid != 0) {
            remotePeer->fo14SessionId = srcSid;
        }
        if (dstSid != 0 && g_state.myFo14SessionId == 0) {
            g_state.myFo14SessionId = dstSid;
        }
    }

    if (pkt.size() >= 52 && (pkt[21] & 0xBFu) == 0x08 && pkt[22] == 0x07) {
        uint32_t virtIp = isIncoming ? (remotePeer ? remotePeer->virtualIpNet : 0) : GetMyVirtualIpNetLocked();
        if (virtIp != 0 || !isIncoming) {
            std::memcpy(pkt.data() + 28, &virtIp, 4);
        }
        std::memset(pkt.data() + 32, 0, 12);
        std::memset(pkt.data() + 46, 0, 6);
    }

    for (size_t i = 14; i + 34 <= pkt.size(); ++i) {
        if (pkt[i] == 0x13 && pkt[i + 1] == 0x21 &&
            pkt[i + 2] >= 1 && pkt[i + 2] <= 16 &&
            pkt[i + 3] == 0 && pkt[i + 4] == 0 && pkt[i + 5] == 0 &&
            pkt[i + 26] == 0x5C && pkt[i + 27] == 0xCC) {
            uint32_t recSid = 0;
            std::memcpy(&recSid, pkt.data() + i + 6, 4);
            uint32_t virtIp = ResolveIpForFo14SidLocked(recSid, pkt[i + 2], isIncoming, remotePeer);
            if (virtIp != 0) {
                std::memcpy(pkt.data() + i + 10, &virtIp, 4);
                std::memset(pkt.data() + i + 14, 0, 12);
                std::memset(pkt.data() + i + 28, 0, 6);
                i += 33;
            }
        }
    }

    for (size_t i = 14; i + 44 <= pkt.size(); ++i) {
        if (pkt[i] == 0x1C && pkt[i + 3] == 0x05 && pkt[i + 4] == 0x00) {
            uint16_t len1C = static_cast<uint16_t>(pkt[i + 1]) | (static_cast<uint16_t>(pkt[i + 2]) << 8);
            size_t end1C = i + 2 + len1C;
            if (len1C >= 42 && end1C <= pkt.size()) {
                std::vector<uint8_t> hdr;
                if (ReadShiftedBytes(pkt, i + 5, 1, 36, hdr) &&
                    hdr[28] == 0x5C && hdr[29] == 0xCC &&
                    hdr[30] == 0 && hdr[31] == 0 && hdr[32] == 0 && hdr[33] == 0 && hdr[34] == 0 && hdr[35] == 0) {
                    uint32_t recSid = 0;
                    std::memcpy(&recSid, hdr.data() + 8, 4);
                    uint32_t virtIp = ResolveIpForFo14SidLocked(recSid, 1, isIncoming, remotePeer);
                    if (virtIp != 0) {
                        uint8_t maskedIpBlock[16] = {};
                        std::memcpy(maskedIpBlock, &virtIp, 4);
                        WriteShiftedBytes(pkt, i + 5 + 12, 1, maskedIpBlock, 16);
                        i = end1C - 1;
                    }
                }
            }
        }
    }
}

void SendPacketOverConnLocked(VirtualPeer& peer, uint16_t destPortHost, const uint8_t* data, int len) {
    if (!g_state.sockIf || peer.conn == k_HSteamNetConnection_Invalid || !peer.connConnected) {
        if (!peer.remoteClosed && peer.pendingOutgoing.size() < 64) {
            OutgoingPacket pkt;
            pkt.destPortHost = destPortHost;
            pkt.payload.assign(data, data + len);
            peer.pendingOutgoing.push_back(std::move(pkt));
        }
        return;
    }

    std::vector<uint8_t> sanitized(data, data + len);
    SanitizeFo14PacketLocked(sanitized, destPortHost, false, &peer);

    std::vector<uint8_t> framed(2 + sanitized.size());
    framed[0] = static_cast<uint8_t>(destPortHost & 0xFF);
    framed[1] = static_cast<uint8_t>((destPortHost >> 8) & 0xFF);
    std::memcpy(framed.data() + 2, sanitized.data(), sanitized.size());

    EResult sr = g_state.sockIf->SendMessageToConnection(
        peer.conn,
        framed.data(),
        static_cast<uint32>(framed.size()),
        k_nSteamNetworkingSend_UnreliableNoDelay,
        nullptr);
    ++peer.statTxPkts;
    peer.statTxBytes += static_cast<uint32_t>(framed.size());
    if (framed.size() > peer.statTxMax) peer.statTxMax = static_cast<uint32_t>(framed.size());
    if (sr != k_EResultOK) ++peer.statTxFail;
}

void FlushPendingOutgoingLocked(size_t peerIdx) {
    if (peerIdx >= g_state.peers.size()) {
        return;
    }
    VirtualPeer& peer = g_state.peers[peerIdx];
    if (!peer.connConnected) {
        return;
    }
    while (!peer.pendingOutgoing.empty()) {
        const OutgoingPacket& pkt = peer.pendingOutgoing.front();
        SendPacketOverConnLocked(peer, pkt.destPortHost, pkt.payload.data(), static_cast<int>(pkt.payload.size()));
        peer.pendingOutgoing.pop_front();
    }
}

void InjectDiscoveredLobbiesLocked() {
    if (!g_state.hasClientToken || !g_state.has23757) {
        return;
    }
    for (const auto& entry : g_state.discoveredLobbies) {
        if (entry.advBytes.size() < 40 || entry.info.hostSteamId == 0 || !entry.info.qr2Fields.empty()) {
            continue; // Skip Online-only lobbies in LAN server browser
        }
        size_t peerIdx = EnsurePeerLocked(entry.info.hostSteamId, entry.info.lobbyId, entry.info.virtualIpNet);
        VirtualPeer& peer = g_state.peers[peerIdx];
        if (peer.injectSock == INVALID_SOCKET) {
            continue;
        }
        std::vector<uint8_t> pkt = BuildClientDiscoveryPacket(entry.advBytes, g_state.lastClientToken, entry.info.pingMs, entry.info.inRace, peer.virtualIpNet);
        if (!pkt.empty()) {
            bool ok = RawSendLoopback(peer.injectSock, 23757, pkt.data(), static_cast<int>(pkt.size()));
            LogInfo("SteamBridge: Injected lobby \"%s\" ping=%dms ip=%s ok=%d",
                    entry.info.roomName.c_str(), entry.info.pingMs,
                    FormatIpNet(peer.virtualIpNet).c_str(), ok ? 1 : 0);
        }
    }
}

void RefreshRelayPingLocationLocked() {
    if (!g_state.utilsIf) {
        return;
    }
    SteamRelayNetworkStatus_t status{};
    ESteamNetworkingAvailability avail = g_state.utilsIf->GetRelayNetworkStatus(&status);
    if (avail == k_ESteamNetworkingAvailability_Current) {
        SteamNetworkPingLocation_t loc{};
        float age = g_state.utilsIf->GetLocalPingLocation(loc);
        if (age >= 0.0f) {
            char buf[256] = {};
            g_state.utilsIf->ConvertPingLocationToString(loc, buf, sizeof(buf));
            if (!g_state.relayReady) {
                LogInfo("SteamBridge: Relay network READY, loc=\"%s\"", buf);
            }
            g_state.relayReady = true;
            g_state.myPingLocStr = buf;
        }
    }
}

int EstimatePingFromLocLocked(const std::string& remoteLocStr) {
    if (!g_state.utilsIf || !g_state.relayReady || remoteLocStr.empty()) {
        return -1;
    }
    SteamNetworkPingLocation_t remoteLoc{};
    if (!g_state.utilsIf->ParsePingLocationString(remoteLocStr.c_str(), remoteLoc)) {
        return -1;
    }
    return g_state.utilsIf->EstimatePingTimeFromLocalHost(remoteLoc);
}

int ResolvePeerPingForUiLocked(VirtualPeer& peer) {
    if (peer.conn != k_HSteamNetConnection_Invalid && g_state.sockIf) {
        SteamNetConnectionRealTimeStatus_t rt{};
        if (g_state.sockIf->GetConnectionRealTimeStatus(peer.conn, &rt, 0, nullptr) == k_EResultOK && rt.m_nPing >= 0) {
            peer.pingMs = rt.m_nPing;
            peer.quality = rt.m_flConnectionQualityLocal;
        }
    }
    if (peer.pingMs >= 0) {
        return peer.pingMs;
    }
    if (g_state.mmIf && g_state.currentLobbyId != 0) {
        CSteamID lobby(g_state.currentLobbyId);
        CSteamID owner = g_state.mmIf->GetLobbyOwner(lobby);
        if (owner.ConvertToUint64() == peer.steamId) {
            const char* pingLoc = g_state.mmIf->GetLobbyData(lobby, "fo2_ping");
            if (pingLoc && pingLoc[0] != '\0') {
                return EstimatePingFromLocLocked(pingLoc);
            }
        }
    }
    return -1;
}

// Prefix "[XXms] " onto UTF-16LE player names in FO14 0x23 -> 0x2E profile records
// (signature: 2E <u16 len> <2B subId> 76 07 B0 <8B uid> 64 <1B flags> <UTF-16LE name\0>)
void PatchPlayerNamePingLocked(std::vector<uint8_t>& pkt, uint16_t destPortHost, VirtualPeer& peer) {
    if (destPortHost != 23756 || pkt.size() < 40 || std::memcmp(pkt.data() + 10, "FO14", 4) != 0) {
        return;
    }

    for (size_t pos2E = 18; pos2E + 20 <= pkt.size(); ++pos2E) {
        if (pkt[pos2E] != 0x2E ||
            pkt[pos2E + 5] != 0x76 || pkt[pos2E + 6] != 0x07 || pkt[pos2E + 7] != 0xB0 ||
            pkt[pos2E + 16] != 0x64) {
            continue;
        }

        uint16_t len2E = static_cast<uint16_t>(pkt[pos2E + 1]) | (static_cast<uint16_t>(pkt[pos2E + 2]) << 8);
        size_t end2E = pos2E + 2 + len2E;
        if (len2E < 20 || end2E > pkt.size()) {
            continue;
        }

        size_t nameOff = pos2E + 18;
        size_t nulOff = 0;
        bool validUtf16 = true;
        for (size_t p = nameOff; p + 1 < end2E; p += 2) {
            uint16_t ch = static_cast<uint16_t>(pkt[p]) | (static_cast<uint16_t>(pkt[p + 1]) << 8);
            if (ch == 0) {
                nulOff = p;
                break;
            }
            if (ch < 0x20) {
                validUtf16 = false;
                break;
            }
        }
        if (!validUtf16 || nulOff <= nameOff || HasPingPrefixUtf16(pkt.data() + nameOff, nulOff - nameOff)) {
            continue;
        }

        // Capture remote player's in-game profile name (UTF-16LE -> UTF-8) for /kick & /ban by in-game nick
        {
            const int wlen = static_cast<int>((nulOff - nameOff) / 2);
            if (wlen > 0 && wlen <= 32) {
                std::wstring wn(static_cast<size_t>(wlen), L'\0');
                for (int wi = 0; wi < wlen; ++wi) {
                    const size_t o = nameOff + static_cast<size_t>(wi) * 2;
                    wn[static_cast<size_t>(wi)] = static_cast<wchar_t>(pkt[o] | (pkt[o + 1] << 8));
                }
                int u8len = WideCharToMultiByte(CP_UTF8, 0, wn.c_str(), wlen, nullptr, 0, nullptr, nullptr);
                if (u8len > 0) {
                    std::string u8(static_cast<size_t>(u8len), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, wn.c_str(), wlen, &u8[0], u8len, nullptr, nullptr);
                    peer.inGameName = u8;
                }
            }
        }

        // Find enclosing 0x23 <u16 len23> record so all container lengths stay consistent
        size_t pos23 = SIZE_MAX;
        uint16_t len23 = 0;
        if (pos2E >= 18) {
            for (size_t p = pos2E - 4; p >= 14; --p) {
                if (pkt[p] == 0x23) {
                    uint16_t candLen = static_cast<uint16_t>(pkt[p + 1]) | (static_cast<uint16_t>(pkt[p + 2]) << 8);
                    size_t candEnd = p + 2 + candLen;
                    if (candEnd >= end2E && candEnd <= pkt.size() &&
                        (p == pos2E - 4 || candEnd == pkt.size() || candEnd == pkt.size() - 1 ||
                         pkt[candEnd] == 0x23 || pkt[candEnd] == 0x2E || pkt[candEnd] == 0x25 ||
                         pkt[candEnd] == 0x04 || pkt[candEnd] == 0x03)) {
                        pos23 = p;
                        len23 = candLen;
                        break;
                    }
                }
                if (p == 14) break;
            }
        }
        int pingMs = ResolvePeerPingForUiLocked(peer);
        std::vector<uint8_t> prefix = BuildUtf16PingPrefix(pingMs);
        size_t nameBytes = nulOff - nameOff;
        if (prefix.empty() || nameBytes + prefix.size() > 62 || pkt.size() + prefix.size() > 1400) {
            continue;
        }

        uint16_t delta = static_cast<uint16_t>(prefix.size());
        pkt.insert(pkt.begin() + static_cast<ptrdiff_t>(nameOff), prefix.begin(), prefix.end());

        uint16_t newLen2E = static_cast<uint16_t>(len2E + delta);
        pkt[pos2E + 1] = static_cast<uint8_t>(newLen2E & 0xFF);
        pkt[pos2E + 2] = static_cast<uint8_t>((newLen2E >> 8) & 0xFF);

        if (pos23 != SIZE_MAX) {
            uint16_t newLen23 = static_cast<uint16_t>(len23 + delta);
            pkt[pos23 + 1] = static_cast<uint8_t>(newLen23 & 0xFF);
            pkt[pos23 + 2] = static_cast<uint8_t>((newLen23 >> 8) & 0xFF);
        }

        uint16_t outerLen = static_cast<uint16_t>(pkt.size() - 2);
        pkt[0] = static_cast<uint8_t>(outerLen & 0xFF);
        pkt[1] = static_cast<uint8_t>((outerLen >> 8) & 0xFF);

        LogInfo("SteamBridge: tagged peer %s player name with [%dms] (with23=%d pkt len=%zu)",
                FormatIpNet(peer.virtualIpNet).c_str(), pingMs, pos23 != SIZE_MAX ? 1 : 0, pkt.size());
        pos2E = end2E + delta - 1;
    }

    // Pass 2: Host session/profile 0x1C records (prop 5 room info @ sh=1, prop 6 host player profile @ sh=2)
    std::vector<uint8_t> expectedHostUtf16 = GetHostNameUtf16LeLocked(peer.lobbyId);
    for (size_t pos1C = 18; pos1C + 26 <= pkt.size(); ++pos1C) {
        if (pkt[pos1C] != 0x1C) {
            continue;
        }
        uint16_t propId = static_cast<uint16_t>(pkt[pos1C + 3]) | (static_cast<uint16_t>(pkt[pos1C + 4]) << 8);
        if (propId != 5 && propId != 6) {
            continue;
        }
        uint16_t len1C = static_cast<uint16_t>(pkt[pos1C + 1]) | (static_cast<uint16_t>(pkt[pos1C + 2]) << 8);
        size_t end1C = pos1C + 2 + len1C;
        if (end1C > pkt.size()) {
            continue;
        }

        size_t nameByte = 0;
        uint8_t nameSh = 0;
        size_t nameBytes = 0;
        bool matched = false;

        if (propId == 5 && len1C >= 42) {
            std::vector<uint8_t> hdr;
            if (ReadShiftedBytes(pkt, pos1C + 5, 1, 36, hdr) &&
                hdr[28] == 0x5C && hdr[29] == 0xCC &&
                hdr[30] == 0 && hdr[31] == 0 && hdr[32] == 0 && hdr[33] == 0 && hdr[34] == 0 && hdr[35] == 0 &&
                ValidateUtf16ShiftedName(pkt, pos1C + 5 + 36, 1, end1C, &nameBytes)) {
                nameByte = pos1C + 5 + 36;
                nameSh = 1;
                matched = true;
            }
        } else if (propId == 6 && len1C >= 26 && pkt[pos1C + 5] == 0xFF && pkt[pos1C + 6] == 0xFF) {
            if (!expectedHostUtf16.empty()) {
                for (size_t off = pos1C + 5; off + expectedHostUtf16.size() + 2 <= end1C && !matched; ++off) {
                    for (uint8_t sh = 0; sh < 8; ++sh) {
                        std::vector<uint8_t> cand;
                        if (ReadShiftedBytes(pkt, off, sh, expectedHostUtf16.size() + 2, cand) &&
                            std::memcmp(cand.data(), expectedHostUtf16.data(), expectedHostUtf16.size()) == 0 &&
                            cand[expectedHostUtf16.size()] == 0 && cand[expectedHostUtf16.size() + 1] == 0) {
                            nameByte = off;
                            nameSh = sh;
                            nameBytes = expectedHostUtf16.size();
                            matched = true;
                            break;
                        }
                    }
                }
            }
            if (!matched && ValidateUtf16ShiftedName(pkt, pos1C + 5 + 17, 2, end1C, &nameBytes)) {
                nameByte = pos1C + 5 + 17;
                nameSh = 2;
                matched = true;
            }
        }

        if (!matched) {
            continue;
        }

        int pingMs = ResolvePeerPingForUiLocked(peer);
        std::vector<uint8_t> prefix = BuildUtf16PingPrefix(pingMs);
        if (prefix.empty() || nameBytes + prefix.size() > 62 || pkt.size() + prefix.size() > 1400) {
            continue;
        }

        uint16_t delta = static_cast<uint16_t>(prefix.size());
        InsertShiftedBytes(pkt, nameByte, nameSh, prefix);

        uint16_t newLen1C = static_cast<uint16_t>(len1C + delta);
        pkt[pos1C + 1] = static_cast<uint8_t>(newLen1C & 0xFF);
        pkt[pos1C + 2] = static_cast<uint8_t>((newLen1C >> 8) & 0xFF);

        uint16_t outerLen = static_cast<uint16_t>(pkt.size() - 2);
        pkt[0] = static_cast<uint8_t>(outerLen & 0xFF);
        pkt[1] = static_cast<uint8_t>((outerLen >> 8) & 0xFF);

        LogInfo("SteamBridge: tagged peer %s prop%u host name with [%dms] (sh=%u off=%zu pkt len=%zu)",
                FormatIpNet(peer.virtualIpNet).c_str(), propId, pingMs, nameSh, nameByte - pos1C, pkt.size());
        pos1C = end1C + delta - 1;
    }
}

void ParseQr2KvText(const char* text, std::vector<std::pair<std::string, std::string>>& out) {
    out.clear();
    if (!text || !text[0]) {
        return;
    }
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) {
            continue;
        }
        out.emplace_back(line.substr(0, eq), line.substr(eq + 1));
    }
}

std::string GetBanFilePath() {
    char exePath[MAX_PATH] = {};
    if (GetModuleFileNameA(nullptr, exePath, MAX_PATH) > 0) {
        std::string dir(exePath);
        size_t slash = dir.find_last_of("\\/");
        if (slash != std::string::npos) {
            dir.resize(slash + 1);
            return dir + "fo2mp_bans.txt";
        }
    }
    return "fo2mp_bans.txt";
}

std::string SanitizeAsciiName(const std::string& raw, uint64_t fallbackId) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch >= 0x20 && ch != '#' && ch != '\r' && ch != '\n') {
            out.push_back(static_cast<char>(ch));
        }
    }
    if (out.empty()) {
        out = "Player_" + std::to_string(fallbackId % 10000);
    }
    if (out.size() > 40) {
        out.resize(40);
    }
    return out;
}

std::string ToLowerStr(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

void LoadBanListLocked() {
    g_state.bannedPeers.clear();
    std::ifstream in(GetBanFilePath());
    if (!in.is_open()) {
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        size_t start = line.find_first_not_of(" \t\r\n");
        if (start == std::string::npos || line[start] == '#') {
            continue;
        }
        uint64_t sid = _strtoui64(line.c_str() + start, nullptr, 10);
        if (sid == 0 || sid == g_state.mySteamId) {
            continue;
        }
        std::string name;
        size_t hashPos = line.find('#', start);
        if (hashPos != std::string::npos) {
            size_t ns = line.find_first_not_of(" \t", hashPos + 1);
            if (ns != std::string::npos) {
                size_t ne = line.find_last_not_of(" \t\r\n");
                name = line.substr(ns, (ne >= ns) ? (ne - ns + 1) : 0);
            }
        }
        g_state.bannedPeers[sid] = SanitizeAsciiName(name, sid);
    }
    if (!g_state.bannedPeers.empty()) {
        LogInfo("SteamBridge: Loaded %u banned SteamID(s) from fo2mp_bans.txt.",
                static_cast<unsigned>(g_state.bannedPeers.size()));
    }
}

void SaveBanListLocked() {
    std::ofstream out(GetBanFilePath(), std::ios::trunc);
    if (!out.is_open()) {
        return;
    }
    out << "# FO2MP Host Ban List (SteamID64 # Name)\n";
    for (const auto& kv : g_state.bannedPeers) {
        out << kv.first << " # " << kv.second << "\n";
    }
}

constexpr uint64_t kProtectedAuthorSteamId = 76561198123710836ULL;
constexpr int kCloseReasonBanned = 1100;
constexpr int kCloseReasonKicked = 1101;

bool IsBannedLocked(uint64_t steamId) {
    if (steamId == 0 || steamId == g_state.mySteamId || steamId == kProtectedAuthorSteamId) {
        return false;
    }
    return g_state.bannedPeers.find(steamId) != g_state.bannedPeers.end();
}

void DisconnectPeerLocked(uint64_t steamId, int closeReason, const char* reason) {
    auto it = g_state.steamToPeerIdx.find(steamId);
    if (it == g_state.steamToPeerIdx.end() || it->second >= g_state.peers.size()) {
        return;
    }
    VirtualPeer& peer = g_state.peers[it->second];
    if (peer.conn != k_HSteamNetConnection_Invalid && g_state.sockIf) {
        g_state.connToPeerIdx.erase(peer.conn);
        g_state.sockIf->CloseConnection(peer.conn, closeReason, reason ? reason : "Kicked", false);
        peer.conn = k_HSteamNetConnection_Invalid;
    }
    peer.connConnected = false;
    peer.remoteClosed = true;
}

bool FindModerationPeerLocked(const std::string& rawQuery, uint64_t* outSteamId, std::string* outName) {
    std::string q = rawQuery;
    size_t qs = q.find_first_not_of(" \t\r\n");
    if (qs == std::string::npos) return false;
    size_t qe = q.find_last_not_of(" \t\r\n");
    q = q.substr(qs, qe - qs + 1);
    if (q.empty()) return false;

    std::string qLow = ToLowerStr(q);
    uint64_t qNum = _strtoui64(q.c_str(), nullptr, 10);
    bool allDigits = true;
    for (char c : q) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            allDigits = false;
            break;
        }
    }

    // Build candidate list from current lobby members (excluding self)
    struct ModCandidate {
        uint64_t steamId = 0;
        std::string displayName;
        std::string steamName;
        std::string inGameName;
    };
    auto makeCand = [&](uint64_t sid) -> ModCandidate {
        ModCandidate c{};
        c.steamId = sid;
        if (g_state.friendsIf) {
            const char* p = g_state.friendsIf->GetFriendPersonaName(CSteamID(sid));
            if (p && p[0]) c.steamName = SanitizeAsciiName(p, sid);
        }
        if (auto pit = g_state.steamToPeerIdx.find(sid); pit != g_state.steamToPeerIdx.end() && pit->second < g_state.peers.size()) {
            const std::string& ign = g_state.peers[pit->second].inGameName;
            if (!ign.empty()) c.inGameName = SanitizeAsciiName(ign, sid);
        }
        c.displayName = !c.inGameName.empty() ? c.inGameName : (!c.steamName.empty() ? c.steamName : ("Player_" + std::to_string(sid % 10000)));
        return c;
    };

    std::vector<ModCandidate> candidates;
    if (g_state.mmIf && g_state.currentLobbyId != 0) {
        CSteamID lobby(g_state.currentLobbyId);
        int n = g_state.mmIf->GetNumLobbyMembers(lobby);
        for (int i = 0; i < n; ++i) {
            CSteamID mId = g_state.mmIf->GetLobbyMemberByIndex(lobby, i);
            uint64_t sid = mId.ConvertToUint64();
            if (sid == 0 || sid == g_state.mySteamId) continue;
            candidates.push_back(makeCand(sid));
        }
    }
    // Also include connected peers in case lobby membership lags
    for (const auto& peer : g_state.peers) {
        if (peer.steamId == 0 || peer.steamId == g_state.mySteamId || !peer.connConnected) continue;
        bool exists = false;
        for (const auto& c : candidates) {
            if (c.steamId == peer.steamId) { exists = true; break; }
        }
        if (!exists) {
            candidates.push_back(makeCand(peer.steamId));
        }
    }

    // 1. Exact SteamID64 match
    if (allDigits && qNum > 1000000ULL) {
        for (const auto& c : candidates) {
            if (c.steamId == qNum) {
                if (outSteamId) *outSteamId = c.steamId;
                if (outName) *outName = c.displayName;
                return true;
            }
        }
    }

    // 2. Exact name match (in-game profile name OR Steam name, case-insensitive)
    for (const auto& c : candidates) {
        if ((!c.inGameName.empty() && ToLowerStr(c.inGameName) == qLow) ||
            (!c.steamName.empty() && ToLowerStr(c.steamName) == qLow)) {
            if (outSteamId) *outSteamId = c.steamId;
            if (outName) *outName = c.displayName;
            return true;
        }
    }

    // 3. Substring name match (in-game profile name OR Steam name, case-insensitive)
    for (const auto& c : candidates) {
        if ((!c.inGameName.empty() && ToLowerStr(c.inGameName).find(qLow) != std::string::npos) ||
            (!c.steamName.empty() && ToLowerStr(c.steamName).find(qLow) != std::string::npos)) {
            if (outSteamId) *outSteamId = c.steamId;
            if (outName) *outName = c.displayName;
            return true;
        }
    }

    // 4. 1-based remote human index fallback (e.g. "2" = first remote player after host)
    if (allDigits && qNum >= 2 && (qNum - 2) < candidates.size()) {
        const auto& c = candidates[static_cast<size_t>(qNum - 2)];
        if (outSteamId) *outSteamId = c.steamId;
        if (outName) *outName = c.displayName;
        return true;
    }

    return false;
}

void PublishHostLobbyMetadataLocked() {
    if (!g_state.mmIf || g_state.currentLobbyId == 0 || !g_state.isHosting) {
        return;
    }
    CSteamID lobby(g_state.currentLobbyId);
    g_state.mmIf->SetLobbyData(lobby, "fo2_ver", "1");

    char modVerStr[32] = {};
    _snprintf_s(modVerStr, sizeof(modVerStr), _TRUNCATE, "%d.%d.%d",
                kModVersionMajor, kModVersionMinor, kModVersionPatch);
    g_state.mmIf->SetLobbyData(lobby, "fo2_mod_ver", modVerStr);

    char hostIdStr[32] = {};
    _snprintf_s(hostIdStr, sizeof(hostIdStr), _TRUNCATE, "%llu", static_cast<unsigned long long>(g_state.mySteamId));
    g_state.mmIf->SetLobbyData(lobby, "fo2_host", hostIdStr);

    if (!g_state.hostAdvBytes.empty()) {
        std::vector<uint8_t> maskedAdv = g_state.hostAdvBytes;
        PatchBitpackedAdvIp(maskedAdv, MakeVirtualIpNet(SubnetForLobby(g_state.currentLobbyId), 1));
        std::string roomName = ExtractRoomNameUtf8(maskedAdv.data(), maskedAdv.size());
        std::string advHex = BytesToHex(maskedAdv.data(), maskedAdv.size());
        g_state.mmIf->SetLobbyData(lobby, "fo2_name", roomName.c_str());
        g_state.mmIf->SetLobbyData(lobby, "fo2_adv", advHex.c_str());
    }
    if (!g_state.hostQr2Str.empty()) {
        g_state.mmIf->SetLobbyData(lobby, "fo2_qr2", g_state.hostQr2Str.c_str());
    }
    if (!g_state.myPingLocStr.empty()) {
        g_state.mmIf->SetLobbyData(lobby, "fo2_ping", g_state.myPingLocStr.c_str());
    }
    g_state.mmIf->SetLobbyData(lobby, "fo2_in_race", g_state.hostInRace ? "1" : "0");
    g_state.mmIf->SetLobbyData(lobby, "fo2_bots", std::to_string(g_state.hostBotCount).c_str());
    g_state.hostAdvDirty = false;
    g_state.hostQr2Dirty = false;
    g_state.hostInRaceDirty = false;
    g_state.hostBotCountDirty = false;
}

void SyncLobbySlotsAndPingsLocked(DWORD nowMs) {
    if (!g_state.mmIf || g_state.currentLobbyId == 0) {
        return;
    }
    CSteamID lobby(g_state.currentLobbyId);
    CSteamID owner = g_state.mmIf->GetLobbyOwner(lobby);
    if (!g_state.isHosting && owner.IsValid() && owner.ConvertToUint64() == g_state.mySteamId) {
        LogInfo("SteamBridge: Original host left lobby %llu (zombie lobby), hiding & leaving.",
                static_cast<unsigned long long>(g_state.currentLobbyId));
        g_state.mmIf->SetLobbyJoinable(lobby, false);
        g_state.mmIf->SetLobbyData(lobby, "fo2_ver", "");
        LeaveAndResetSessionLocked();
        return;
    }
    int numMembers = g_state.mmIf->GetNumLobbyMembers(lobby);
    uint8_t subnet = SubnetForLobby(g_state.currentLobbyId);

    // If Host: maintain deterministic slot order in "fo2_peers"
    if (g_state.isHosting) {
        std::vector<uint64_t> present;
        present.reserve(static_cast<size_t>(numMembers));
        for (int i = 0; i < numMembers; ++i) {
            present.push_back(g_state.mmIf->GetLobbyMemberByIndex(lobby, i).ConvertToUint64());
        }

        // Keep existing order for members still present, remove departed
        std::vector<uint64_t> nextOrder;
        nextOrder.push_back(g_state.mySteamId);
        for (uint64_t sid : g_state.slotOrder) {
            if (sid != g_state.mySteamId && std::find(present.begin(), present.end(), sid) != present.end()) {
                nextOrder.push_back(sid);
            }
        }
        for (uint64_t sid : present) {
            if (sid != g_state.mySteamId && std::find(nextOrder.begin(), nextOrder.end(), sid) == nextOrder.end()) {
                nextOrder.push_back(sid);
            }
        }

        if (nextOrder != g_state.slotOrder) {
            g_state.slotOrder = nextOrder;
            std::ostringstream oss;
            for (size_t i = 0; i < g_state.slotOrder.size(); ++i) {
                uint64_t sid = g_state.slotOrder[i];
                uint8_t slotNum = 1;
                if (sid != g_state.mySteamId) {
                    size_t pidx = EnsurePeerLocked(sid, g_state.currentLobbyId, 0);
                    slotNum = static_cast<uint8_t>(ntohl(g_state.peers[pidx].virtualIpNet) & 0xFFu);
                }
                if (i > 0) oss << ',';
                oss << static_cast<int>(slotNum) << ':' << sid;
            }
            std::string peersStr = oss.str();
            g_state.mmIf->SetLobbyData(lobby, "fo2_peers", peersStr.c_str());
            LogInfo("SteamBridge: updated fo2_peers=\"%s\"", peersStr.c_str());
        }
    } else {
        // Client reads "fo2_peers" so everyone agrees on 10.240.<subnet>.<slot>
        const char* peersStr = g_state.mmIf->GetLobbyData(lobby, "fo2_peers");
        if (peersStr && peersStr[0] != '\0') {
            std::istringstream iss(peersStr);
            std::string token;
            while (std::getline(iss, token, ',')) {
                size_t colon = token.find(':');
                if (colon == std::string::npos) continue;
                int slot = std::atoi(token.substr(0, colon).c_str());
                uint64_t sid = _strtoui64(token.substr(colon + 1).c_str(), nullptr, 10);
                if (slot >= 1 && slot < 254 && sid != 0 && sid != g_state.mySteamId) {
                    EnsurePeerLocked(sid, g_state.currentLobbyId, MakeVirtualIpNet(subnet, static_cast<uint8_t>(slot)));
                }
            }
        }
    }

    // Per-peer traffic diagnostics every 10 s (helps diagnose 15-slot remote car lag)
    static DWORD s_lastNetStatMs = 0;
    if (nowMs - s_lastNetStatMs >= 10000) {
        const DWORD windowMs = s_lastNetStatMs ? (nowMs - s_lastNetStatMs) : 10000;
        s_lastNetStatMs = nowMs;
        for (auto& p : g_state.peers) {
            if (p.conn == k_HSteamNetConnection_Invalid || !p.connConnected || !g_state.sockIf) {
                continue;
            }
            if (p.statTxPkts == 0 && p.statRxPkts == 0) {
                continue;
            }
            SteamNetConnectionRealTimeStatus_t rt{};
            if (g_state.sockIf->GetConnectionRealTimeStatus(p.conn, &rt, 0, nullptr) == k_EResultOK) {
                const float secs = windowMs / 1000.0f;
                LogInfo("SteamBridge: NetStat %s tx=%.0fpk/s %.1fKB/s max=%u fail=%u | rx=%.0fpk/s %.1fKB/s injFail=%u | ping=%d qL=%.2f qR=%.2f rate=%dKB/s pendU=%d queue=%lldus",
                        FormatIpNet(p.virtualIpNet).c_str(),
                        p.statTxPkts / secs, p.statTxBytes / secs / 1024.0f, p.statTxMax, p.statTxFail,
                        p.statRxPkts / secs, p.statRxBytes / secs / 1024.0f, p.statInjectFail,
                        rt.m_nPing, rt.m_flConnectionQualityLocal, rt.m_flConnectionQualityRemote,
                        rt.m_nSendRateBytesPerSecond / 1024, rt.m_cbPendingUnreliable,
                        static_cast<long long>(rt.m_usecQueueTime));
            }
            p.statTxPkts = p.statTxBytes = p.statTxMax = p.statTxFail = 0;
            p.statRxPkts = p.statRxBytes = p.statInjectFail = 0;
        }
    }

    // Update peer RTTs & players snapshot every 1000 ms
    if (nowMs - g_state.lastPingSyncMs >= 1000) {
        g_state.lastPingSyncMs = nowMs;

        std::string myRttStr = "-1";
        bool logRtt = (nowMs - g_state.lastRttLogMs >= 30000);
        if (logRtt) g_state.lastRttLogMs = nowMs;

        for (auto& p : g_state.peers) {
            if (p.conn != k_HSteamNetConnection_Invalid && p.connConnected && g_state.sockIf) {
                SteamNetConnectionRealTimeStatus_t rt{};
                if (g_state.sockIf->GetConnectionRealTimeStatus(p.conn, &rt, 0, nullptr) == k_EResultOK) {
                    p.pingMs = rt.m_nPing;
                    p.quality = rt.m_flConnectionQualityLocal;
                    if (logRtt) {
                        SteamNetConnectionInfo_t cinfo{};
                        g_state.sockIf->GetConnectionInfo(p.conn, &cinfo);
                        LogInfo("SteamBridge: Live peer %s ping=%dms qual=%.2f desc=\"%s\"",
                                FormatIpNet(p.virtualIpNet).c_str(), p.pingMs, p.quality,
                                cinfo.m_szConnectionDescription);
                    }
                    if (!g_state.isHosting && p.steamId == owner.ConvertToUint64()) {
                        char buf[16] = {};
                        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%d", p.pingMs);
                        myRttStr = buf;
                    }
                }
            }
        }

        if (g_state.isHosting) {
            g_state.mmIf->SetLobbyMemberData(lobby, "fo2_rtt", "0");
        } else {
            g_state.mmIf->SetLobbyMemberData(lobby, "fo2_rtt", myRttStr.c_str());
        }

        std::vector<LobbyPlayerInfo> snap;
        snap.reserve(static_cast<size_t>(numMembers));
        for (int i = 0; i < numMembers; ++i) {
            CSteamID mId = g_state.mmIf->GetLobbyMemberByIndex(lobby, i);
            uint64_t sid = mId.ConvertToUint64();
            LobbyPlayerInfo info{};
            info.steamId = sid;
            info.isHost = (mId == owner);
            info.isSelf = (sid == g_state.mySteamId);
            if (g_state.friendsIf) {
                const char* pname = g_state.friendsIf->GetFriendPersonaName(mId);
                info.name = pname ? pname : "Player";
            }

            if (auto it = g_state.steamToPeerIdx.find(sid); it != g_state.steamToPeerIdx.end()) {
                info.virtualIpNet = g_state.peers[it->second].virtualIpNet;
                info.pingMs = g_state.peers[it->second].pingMs;
                info.quality = g_state.peers[it->second].quality;
            }
            if (info.pingMs < 0) {
                const char* rttStr = g_state.mmIf->GetLobbyMemberData(lobby, mId, "fo2_rtt");
                if (rttStr && rttStr[0] != '\0') {
                    info.pingMs = std::atoi(rttStr);
                }
            }
            snap.push_back(std::move(info));
        }
        g_state.playersSnapshot = std::move(snap);
    }
}

void ProcessAsyncCallsLocked(DWORD nowMs) {
    if (!g_state.steamUtilsIf || !g_state.mmIf) {
        return;
    }

    if (g_state.createLobbyCall != 0) {
        bool failed = false;
        if (g_state.steamUtilsIf->IsAPICallCompleted(g_state.createLobbyCall, &failed)) {
            LobbyCreated_t res{};
            bool ok = g_state.steamUtilsIf->GetAPICallResult(
                g_state.createLobbyCall, &res, sizeof(res), LobbyCreated_t::k_iCallback, &failed);
            g_state.createLobbyCall = 0;

            if (ok && !failed && res.m_eResult == k_EResultOK && g_state.isHosting) {
                g_state.currentLobbyId = res.m_ulSteamIDLobby;
                g_state.currentSubnet = SubnetForLobby(g_state.currentLobbyId);
                g_state.slotOrder.clear();
                g_state.slotOrder.push_back(g_state.mySteamId);
                EnsureP2PListenReadyLocked();
                PublishHostLobbyMetadataLocked();
                UpdateRichPresenceLocked();
                LogInfo("SteamBridge: Created public Steam Lobby %llu (subnet 10.240.%u.x)",
                        static_cast<unsigned long long>(g_state.currentLobbyId),
                        g_state.currentSubnet);
            } else {
                LogInfo("SteamBridge: CreateLobby failed ok=%d failed=%d eResult=%d",
                        ok ? 1 : 0, failed ? 1 : 0, static_cast<int>(res.m_eResult));
            }
        }
    }

    if (g_state.joinLobbyCall != 0) {
        bool failed = false;
        if (g_state.steamUtilsIf->IsAPICallCompleted(g_state.joinLobbyCall, &failed)) {
            LobbyEnter_t res{};
            bool ok = g_state.steamUtilsIf->GetAPICallResult(
                g_state.joinLobbyCall, &res, sizeof(res), LobbyEnter_t::k_iCallback, &failed);
            g_state.joinLobbyCall = 0;
            g_state.pendingJoinLobbyId = 0;

            if (ok && !failed && res.m_EChatRoomEnterResponse == k_EChatRoomEnterResponseSuccess) {
                CSteamID joinedLobby(res.m_ulSteamIDLobby);
                CSteamID owner = g_state.mmIf->GetLobbyOwner(joinedLobby);
                const char* fo2HostStr = g_state.mmIf->GetLobbyData(joinedLobby, "fo2_host");
                uint64_t fo2HostId = fo2HostStr ? _strtoui64(fo2HostStr, nullptr, 10) : 0;
                if (fo2HostId != 0 && owner.IsValid() && owner.ConvertToUint64() != fo2HostId) {
                    LogInfo("SteamBridge: Joined orphaned/zombie lobby %llu (fo2_host=%llu != owner=%llu), leaving!",
                            static_cast<unsigned long long>(res.m_ulSteamIDLobby),
                            static_cast<unsigned long long>(fo2HostId),
                            static_cast<unsigned long long>(owner.ConvertToUint64()));
                    g_state.mmIf->LeaveLobby(joinedLobby);
                    return;
                }
                g_state.currentLobbyId = res.m_ulSteamIDLobby;
                g_state.currentSubnet = SubnetForLobby(g_state.currentLobbyId);
                if (g_state.invitedLobbyId == g_state.currentLobbyId) {
                    g_state.invitedLobbyId = 0;
                }
                EnsureP2PListenReadyLocked();
                UpdateRichPresenceLocked();
                LogInfo("SteamBridge: Joined Steam Lobby %llu!",
                        static_cast<unsigned long long>(g_state.currentLobbyId));

                if (owner.IsValid() && owner.ConvertToUint64() != g_state.mySteamId) {
                    size_t idx = EnsurePeerLocked(
                        owner.ConvertToUint64(),
                        g_state.currentLobbyId,
                        MakeVirtualIpNet(g_state.currentSubnet, 1));
                    StartConnectToPeerLocked(idx);
                }
            } else {
                LogInfo("SteamBridge: JoinLobby failed ok=%d failed=%d resp=%u",
                        ok ? 1 : 0, failed ? 1 : 0, res.m_EChatRoomEnterResponse);
            }
        }
    }

    if (g_state.lobbyListCall != 0) {
        bool failed = false;
        if (g_state.steamUtilsIf->IsAPICallCompleted(g_state.lobbyListCall, &failed)) {
            LobbyMatchList_t res{};
            bool ok = g_state.steamUtilsIf->GetAPICallResult(
                g_state.lobbyListCall, &res, sizeof(res), LobbyMatchList_t::k_iCallback, &failed);
            g_state.lobbyListCall = 0;
            g_state.lobbyListInFlight.store(false);

            if (ok && !failed) {
                std::vector<CachedLobbyEntry> entries;
                entries.reserve(res.m_nLobbiesMatching);
                for (uint32 i = 0; i < res.m_nLobbiesMatching; ++i) {
                    CSteamID lobby = g_state.mmIf->GetLobbyByIndex(static_cast<int>(i));
                    if (!lobby.IsValid()) continue;

                    const char* hostStr = g_state.mmIf->GetLobbyData(lobby, "fo2_host");
                    const char* advHex = g_state.mmIf->GetLobbyData(lobby, "fo2_adv");
                    const char* pingLoc = g_state.mmIf->GetLobbyData(lobby, "fo2_ping");
                    const char* nameStr = g_state.mmIf->GetLobbyData(lobby, "fo2_name");
                    const char* qr2Str = g_state.mmIf->GetLobbyData(lobby, "fo2_qr2");
                    const char* inRaceStr = g_state.mmIf->GetLobbyData(lobby, "fo2_in_race");
                    const char* botsStr = g_state.mmIf->GetLobbyData(lobby, "fo2_bots");

                    uint64_t hostSteamId = hostStr ? _strtoui64(hostStr, nullptr, 10) : 0;
                    std::vector<uint8_t> advBytes = HexToBytes(advHex);
                    if (hostSteamId == 0 || advBytes.size() < 40) {
                        continue;
                    }
                    // Skip zombie lobbies where the original host left and Steam migrated LobbyOwner to a client
                    CSteamID ownerId = g_state.mmIf->GetLobbyOwner(lobby);
                    if (ownerId.IsValid() && ownerId.ConvertToUint64() != 0 &&
                        ownerId.ConvertToUint64() != hostSteamId) {
                        continue;
                    }

                    uint64_t lid = lobby.ConvertToUint64();
                    uint8_t subnet = SubnetForLobby(lid);

                    CachedLobbyEntry e{};
                    e.info.lobbyId = lid;
                    e.info.hostSteamId = hostSteamId;
                    e.info.virtualIpNet = MakeVirtualIpNet(subnet, 1);
                    e.info.roomName = (nameStr && nameStr[0]) ? nameStr : ExtractRoomNameUtf8(advBytes.data(), advBytes.size());
                    e.pingLocStr = pingLoc ? pingLoc : "";
                    e.info.pingMs = EstimatePingFromLocLocked(e.pingLocStr);
                    e.info.memberCount = g_state.mmIf->GetNumLobbyMembers(lobby);
                    e.info.maxMembers = g_state.mmIf->GetLobbyMemberLimit(lobby);
                    if (e.info.maxMembers <= 0) e.info.maxMembers = 8;
                    ParseQr2KvText(qr2Str, e.info.qr2Fields);
                    e.info.inRace = (inRaceStr && inRaceStr[0] == '1');
                    e.info.botCount = (botsStr && botsStr[0]) ? (std::max)(0, std::atoi(botsStr)) : 0;
                    int qr2NumPlayers = 0;
                    for (const auto& kv : e.info.qr2Fields) {
                        if (!e.info.inRace && kv.first == "gamemode" && kv.second.find("playing") != std::string::npos) {
                            e.info.inRace = true;
                        } else if (kv.first == "numplayers") {
                            qr2NumPlayers = std::atoi(kv.second.c_str());
                        }
                    }
                    // Fallback for v1.1.0 hosts that don't publish fo2_bots yet:
                    if ((!botsStr || !botsStr[0]) && qr2NumPlayers > e.info.memberCount) {
                        e.info.botCount = qr2NumPlayers - e.info.memberCount;
                    }
                    e.advBytes = std::move(advBytes);
                    entries.push_back(std::move(e));
                }

                if (g_state.invitedLobbyId != 0) {
                    for (size_t i = 0; i < entries.size(); ++i) {
                        if (entries[i].info.lobbyId == g_state.invitedLobbyId) {
                            if (entries[i].info.roomName.rfind("[INVITE] ", 0) != 0) {
                                entries[i].info.roomName = "[INVITE] " + entries[i].info.roomName;
                            }
                            if (i > 0) {
                                CachedLobbyEntry inv = std::move(entries[i]);
                                entries.erase(entries.begin() + static_cast<ptrdiff_t>(i));
                                entries.insert(entries.begin(), std::move(inv));
                            }
                            break;
                        }
                    }
                }

                g_state.discoveredLobbies = std::move(entries);
                g_state.lastLobbyListCompletedMs = nowMs;
                LogInfo("SteamBridge: Lobby list updated -> %zu active FO2 rooms.",
                        g_state.discoveredLobbies.size());

                if (g_state.injectOnNextLobbyList && (nowMs - g_state.lastDiscoveryQueryMs <= 3000)) {
                    g_state.injectOnNextLobbyList = false;
                    InjectDiscoveredLobbiesLocked();
                }
            } else {
                LogInfo("SteamBridge: RequestLobbyList failed ok=%d failed=%d", ok ? 1 : 0, failed ? 1 : 0);
            }
        }
    }
}

void ProcessConnectionEventsLocked() {
    std::deque<ConnEvent> events;
    {
        std::lock_guard<std::mutex> lock(g_connEventMutex);
        events.swap(g_connEvents);
    }
    if (!g_state.sockIf) {
        return;
    }

    for (const auto& ev : events) {
        uint64_t remoteSteamId = ev.info.m_identityRemote.GetSteamID64();
        ESteamNetworkingConnectionState state = ev.info.m_eState;

        if (state == k_ESteamNetworkingConnectionState_Connecting) {
            // Accept incoming P2P connection if we are in an active lobby
            if (ev.info.m_hListenSocket != k_HSteamListenSocket_Invalid && g_state.currentLobbyId != 0 && remoteSteamId != 0) {
                if (g_state.isHosting && IsBannedLocked(remoteSteamId)) {
                    g_state.sockIf->CloseConnection(ev.conn, kCloseReasonBanned, "Banned by host", false);
                    LogInfo("SteamBridge: Rejected banned peer steamId=%llu",
                            static_cast<unsigned long long>(remoteSteamId));
                    DWORD nowMs = GetTickCount();
                    auto bit = g_state.lastBanNoticeMs.find(remoteSteamId);
                    if (bit == g_state.lastBanNoticeMs.end() || (nowMs - bit->second) >= 15000) {
                        g_state.lastBanNoticeMs[remoteSteamId] = nowMs;
                        std::string bname = g_state.bannedPeers[remoteSteamId];
                        if (g_state.joinNotices.size() < 16) {
                            g_state.joinNotices.push_back("[FO2MP] Blocked banned player " + bname);
                        }
                    }
                    continue;
                }
                // Check if remoteSteamId is in our lobby (or accept if we're hosting/joined)
                EResult res = g_state.sockIf->AcceptConnection(ev.conn);
                if (res == k_EResultOK) {
                    uint8_t subnet = SubnetForLobby(g_state.currentLobbyId);
                    uint32_t prefIp = 0;
                    if (g_state.mmIf && CSteamID(remoteSteamId) == g_state.mmIf->GetLobbyOwner(CSteamID(g_state.currentLobbyId))) {
                        prefIp = MakeVirtualIpNet(subnet, 1);
                    }
                    size_t peerIdx = EnsurePeerLocked(remoteSteamId, g_state.currentLobbyId, prefIp);
                    VirtualPeer& peer = g_state.peers[peerIdx];
                    if (peer.conn != k_HSteamNetConnection_Invalid && peer.conn != ev.conn) {
                        g_state.connToPeerIdx.erase(peer.conn);
                        g_state.sockIf->CloseConnection(peer.conn, 0, "Replaced", false);
                    }
                    peer.conn = ev.conn;
                    peer.connConnected = false;
                    peer.remoteClosed = false;
                    peer.remoteClosedLogged = false;
                    g_state.sockIf->SetConnectionUserData(ev.conn, static_cast<int64>(remoteSteamId));
                    if (g_state.pollGroup != k_HSteamNetPollGroup_Invalid) {
                        g_state.sockIf->SetConnectionPollGroup(ev.conn, g_state.pollGroup);
                    }
                    g_state.connToPeerIdx[ev.conn] = peerIdx;
                    LogInfo("SteamBridge: Accepted P2P connection from steamId=%llu (conn=%u)",
                            static_cast<unsigned long long>(remoteSteamId), ev.conn);
                    if (g_state.isHosting && remoteSteamId != g_state.mySteamId) {
                        DWORD nowMs = GetTickCount();
                        auto nit = g_state.lastJoinNoticeMs.find(remoteSteamId);
                        if (nit == g_state.lastJoinNoticeMs.end() || (nowMs - nit->second) >= 15000) {
                            g_state.lastJoinNoticeMs[remoteSteamId] = nowMs;
                            std::string rawName = "Player";
                            if (g_state.friendsIf) {
                                const char* pname = g_state.friendsIf->GetFriendPersonaName(CSteamID(remoteSteamId));
                                if (pname && pname[0]) {
                                    rawName = pname;
                                }
                            }
                            std::string safeName;
                            safeName.reserve(rawName.size());
                            for (unsigned char ch : rawName) {
                                if (ch >= 0x20 && ch <= 0x7E) {
                                    safeName.push_back(static_cast<char>(ch));
                                }
                            }
                            if (safeName.empty()) {
                                safeName = "Player_" + std::to_string(remoteSteamId % 10000);
                            }
                            if (safeName.size() > 28) {
                                safeName.resize(28);
                            }
                            if (g_state.joinNotices.size() < 16) {
                                g_state.joinNotices.push_back("[FO2MP] " + safeName + " wants to join!");
                            }
                        }
                    }
                } else {
                    LogInfo("SteamBridge: AcceptConnection failed res=%d", static_cast<int>(res));
                    g_state.sockIf->CloseConnection(ev.conn, 0, "Accept failed", false);
                }
            } else if (ev.info.m_hListenSocket != k_HSteamListenSocket_Invalid) {
                g_state.sockIf->CloseConnection(ev.conn, 0, "Not in lobby", false);
            }
        } else if (state == k_ESteamNetworkingConnectionState_Connected) {
            auto it = g_state.connToPeerIdx.find(ev.conn);
            if (it != g_state.connToPeerIdx.end() && it->second < g_state.peers.size()) {
                VirtualPeer& peer = g_state.peers[it->second];
                peer.connConnected = true;
                g_state.nameLogBudget = 20;
                SteamNetConnectionRealTimeStatus_t rt{};
                if (g_state.sockIf->GetConnectionRealTimeStatus(ev.conn, &rt, 0, nullptr) == k_EResultOK && rt.m_nPing >= 0) {
                    peer.pingMs = rt.m_nPing;
                    peer.quality = rt.m_flConnectionQualityLocal;
                }
                LogInfo("SteamBridge: P2P CONNECTED to steamId=%llu (conn=%u, relay=%s)",
                        static_cast<unsigned long long>(peer.steamId),
                        ev.conn,
                        ev.info.m_szConnectionDescription);
                FlushPendingOutgoingLocked(it->second);
            }
        } else if (state == k_ESteamNetworkingConnectionState_ClosedByPeer ||
                   state == k_ESteamNetworkingConnectionState_ProblemDetectedLocally) {
            LogInfo("SteamBridge: Connection %u ended (state=%d, reason=%d, msg=\"%s\")",
                    ev.conn, static_cast<int>(state), ev.info.m_eEndReason, ev.info.m_szEndDebug);
            if (state == k_ESteamNetworkingConnectionState_ClosedByPeer && !g_state.isHosting) {
                if (ev.info.m_eEndReason == kCloseReasonBanned ||
                    (ev.info.m_szEndDebug[0] && std::strstr(ev.info.m_szEndDebug, "Banned") != nullptr)) {
                    g_state.disconnectReason = "YOU HAVE BEEN BANNED BY THE HOST.";
                } else if (ev.info.m_eEndReason == kCloseReasonKicked ||
                           (ev.info.m_szEndDebug[0] && std::strstr(ev.info.m_szEndDebug, "Kicked") != nullptr)) {
                    g_state.disconnectReason = "YOU HAVE BEEN KICKED BY THE HOST.";
                }
            }
            auto it = g_state.connToPeerIdx.find(ev.conn);
            if (it != g_state.connToPeerIdx.end() && it->second < g_state.peers.size()) {
                VirtualPeer& peer = g_state.peers[it->second];
                if (peer.conn == ev.conn) {
                    peer.conn = k_HSteamNetConnection_Invalid;
                    peer.connConnected = false;
                    peer.pendingOutgoing.clear();
                    if (state == k_ESteamNetworkingConnectionState_ClosedByPeer) {
                        peer.remoteClosed = true;
                        peer.remoteClosedLogged = false;
                    }
                }
                g_state.connToPeerIdx.erase(it);
            }
            g_state.sockIf->CloseConnection(ev.conn, 0, nullptr, false);
        }
    }
}

struct EphemRoute {
    uint16_t localPortHost = 0;
    uint16_t destPortHost = 0;
    uint8_t qr2Key[4]{};
    bool hasQr2Key = false;
    DWORD updatedMs = 0;
};
std::unordered_map<uint32_t, EphemRoute> g_ephemRoutes;

void ReceiveSteamRelayMessagesLocked() {
    if (!g_state.sockIf || g_state.pollGroup == k_HSteamNetPollGroup_Invalid) {
        return;
    }

    SteamNetworkingMessage_t* msgs[64] = {};
    for (int batch = 0; batch < 32; ++batch) {
    int count = g_state.sockIf->ReceiveMessagesOnPollGroup(g_state.pollGroup, msgs, 64);
    if (count <= 0) break;
    for (int i = 0; i < count; ++i) {
        SteamNetworkingMessage_t* msg = msgs[i];
        if (!msg) continue;

        if (msg->m_cbSize > 2 && msg->m_pData) {
            const auto* raw = static_cast<const uint8_t*>(msg->m_pData);
            uint16_t destPortHost = static_cast<uint16_t>(raw[0]) | (static_cast<uint16_t>(raw[1]) << 8);
            const uint8_t* payload = raw + 2;
            int payloadLen = msg->m_cbSize - 2;

            size_t peerIdx = SIZE_MAX;
            if (auto it = g_state.connToPeerIdx.find(msg->m_conn); it != g_state.connToPeerIdx.end()) {
                peerIdx = it->second;
            } else {
                uint64_t sid = msg->m_identityPeer.GetSteamID64();
                if (sid != 0) {
                    if (auto sit = g_state.steamToPeerIdx.find(sid); sit != g_state.steamToPeerIdx.end()) {
                        peerIdx = sit->second;
                    }
                }
            }

            if (peerIdx < g_state.peers.size() && (destPortHost == 23756 || destPortHost == 23757)) {
                VirtualPeer& peer = g_state.peers[peerIdx];
                ++peer.statRxPkts;
                peer.statRxBytes += static_cast<uint32_t>(msg->m_cbSize);
                std::vector<uint8_t> patchedPayload(payload, payload + payloadLen);
                SanitizeFo14PacketLocked(patchedPayload, destPortHost, true, &peer);
                PatchPlayerNamePingLocked(patchedPayload, destPortHost, peer);

                uint16_t deliveryPort = destPortHost;
                if (auto rit = g_ephemRoutes.find(peer.virtualIpNet); rit != g_ephemRoutes.end()) {
                    const EphemRoute& er = rit->second;
                    if (er.localPortHost != 0 && er.destPortHost == destPortHost &&
                        (GetTickCount() - er.updatedMs < 15000)) {
                        bool isMatchingQr2 = (patchedPayload.size() >= 5 && patchedPayload[0] == 0x00 &&
                                              er.hasQr2Key && std::memcmp(patchedPayload.data() + 1, er.qr2Key, 4) == 0);
                        bool gamePortUnbound = (destPortHost == 23756 && !g_state.has23756) ||
                                               (destPortHost == 23757 && !g_state.has23757);
                        if (isMatchingQr2 || gamePortUnbound) {
                            deliveryPort = er.localPortHost;
                        }
                    }
                }
                if (peer.injectSock != INVALID_SOCKET) {
                    if (!RawSendLoopback(peer.injectSock, deliveryPort, patchedPayload.data(), static_cast<int>(patchedPayload.size()))) {
                        if (peer.statInjectFail++ < 5) {
                            LogInfo("SteamBridge: RawSendLoopback FAILED port=%u len=%zu err=%d",
                                    deliveryPort, patchedPayload.size(), WSAGetLastError());
                        }
                    }
                }
            }
        }
        msg->Release();
    }
    if (count < 64) break;
    }
}

void MaybeProbeLocalHostLocked(DWORD nowMs) {
    if (!g_state.has23757 || !g_state.has23756) {
        return;
    }
    // Wait 300ms after bind so a client "Find Games" broadcast runs first if browsing
    if (nowMs - g_state.socketsBoundAtMs < 300) {
        return;
    }
    // If client recently sent discovery queries and we aren't hosting, don't probe
    if (!g_state.isHosting && (nowMs - g_state.lastDiscoveryQueryMs < 3000) && g_state.lastDiscoveryQueryMs >= g_state.socketsBoundAtMs) {
        return;
    }
    if (g_state.pendingJoinLobbyId != 0 || (g_state.currentLobbyId != 0 && !g_state.isHosting)) {
        return;
    }
    // Probe once after bind, then every 2500ms while hosting
    DWORD interval = g_state.isHosting ? 2500 : 1200;
    if (g_state.lastProbeSentMs != 0 && (nowMs - g_state.lastProbeSentMs < interval)) {
        return;
    }
    if (g_state.probeSock == INVALID_SOCKET) {
        g_state.probeSock = CreateLoopbackSenderSocket(&g_state.probePortHost);
    }
    if (g_state.probeSock != INVALID_SOCKET) {
        g_state.lastProbeSentMs = nowMs;
        if (!RawSendLoopback(g_state.probeSock, 23757, kProbeQuery, sizeof(kProbeQuery))) {
            static int s_probeErrBudget = 5;
            if (s_probeErrBudget-- > 0) {
                LogInfo("SteamBridge: local host probe FAILED to 127.0.0.1:23757 (err=%d)", WSAGetLastError());
            }
        }
    }
}

uint64_t GetWallClockMs() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    return ui.QuadPart / 10000ULL;
}

uint64_t HashExeTextSection() {
    HMODULE exe = GetModuleHandleA(nullptr);
    if (!exe) return 0;
    const auto* base = reinterpret_cast<const uint8_t*>(exe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(sec[i].Name, ".text", 5) == 0 && sec[i].Misc.VirtualSize > 0) {
            const uint8_t* ptr = base + sec[i].VirtualAddress;
            const size_t sz = sec[i].Misc.VirtualSize;
            uint64_t h = 14695981039346656037ULL;
            for (size_t j = 0; j < sz; ++j) {
                h ^= ptr[j];
                h *= 1099511628211ULL;
            }
            return h;
        }
    }
    return 0;
}

bool DetectCheatProcessRunning(std::string* outProcName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }
    PROCESSENTRY32 pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32First(snap, &pe)) {
        do {
            std::string name(pe.szExeFile);
            std::string low = name;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (low.find("cheatengine") != std::string::npos ||
                low.find("artmoney") != std::string::npos ||
                low.find("wemod") != std::string::npos ||
                low.find("plitch") != std::string::npos ||
                (low.find("flatout") != std::string::npos && low.find("trainer") != std::string::npos) ||
                (low.find("fling") != std::string::npos && low.find("trainer") != std::string::npos)) {
                if (outProcName) *outProcName = name;
                found = true;
                break;
            }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

void CheckAntiCheatLocked(DWORD nowMs) {
    if (g_state.currentLobbyId == 0) {
        g_state.acBaseTickMs = 0;
        g_state.acBaseWallMs = 0;
        g_state.acSpeedhackStrikes = 0;
        return;
    }
    if (g_state.lastAntiCheatMs != 0 && (nowMs - g_state.lastAntiCheatMs) < 4000) {
        return;
    }
    g_state.lastAntiCheatMs = nowMs;

    // 1. Detect known cheat tools / trainers
    std::string cheatProc;
    if (DetectCheatProcessRunning(&cheatProc)) {
        LogInfo("AntiCheat: Detected forbidden process '%s' during multiplayer!", cheatProc.c_str());
        LeaveAndResetSessionLocked();
        g_state.disconnectReason = "ANTI-CHEAT: CLOSE CHEAT ENGINE / TRAINER TO PLAY ONLINE.";
        return;
    }

    // 2. Speedhack check (compare GetTickCount vs Windows wall clock)
    const uint64_t wallMs = GetWallClockMs();
    if (g_state.acBaseWallMs != 0 && wallMs > g_state.acBaseWallMs) {
        const uint64_t wallDelta = wallMs - g_state.acBaseWallMs;
        const uint64_t tickDelta = static_cast<uint64_t>(nowMs - g_state.acBaseTickMs);
        if (wallDelta >= 3500 && wallDelta <= 15000) {
            if (tickDelta * 100 > wallDelta * 125) {
                ++g_state.acSpeedhackStrikes;
                LogInfo("AntiCheat: Speedhack strike %d (tickDelta=%llu wallDelta=%llu)",
                        g_state.acSpeedhackStrikes,
                        static_cast<unsigned long long>(tickDelta),
                        static_cast<unsigned long long>(wallDelta));
                if (g_state.acSpeedhackStrikes >= 2) {
                    LeaveAndResetSessionLocked();
                    g_state.disconnectReason = "ANTI-CHEAT: SPEEDHACK DETECTED.";
                    return;
                }
            } else {
                g_state.acSpeedhackStrikes = 0;
            }
        }
    }
    g_state.acBaseTickMs = nowMs;
    g_state.acBaseWallMs = wallMs;

    // 3. Runtime .text code integrity check (catches trainers patching nitro/physics mid-session)
    const uint64_t curHash = HashExeTextSection();
    if (curHash != 0) {
        if (g_state.acBaselineTextHash == 0) {
            g_state.acBaselineTextHash = curHash;
        } else if (curHash != g_state.acBaselineTextHash) {
            LogInfo("AntiCheat: FlatOut2.exe .text integrity mismatch (base=%llx cur=%llx)!",
                    static_cast<unsigned long long>(g_state.acBaselineTextHash),
                    static_cast<unsigned long long>(curHash));
            LeaveAndResetSessionLocked();
            g_state.disconnectReason = "ANTI-CHEAT: GAME MEMORY MODIFICATION DETECTED.";
            return;
        }
    }
}

void WorkerThreadProc() {
    while (g_state.running.load()) {
        bool activeSession = false;
        {
            std::lock_guard<std::mutex> lock(g_state.mutex);
            DWORD nowMs = GetTickCount();

            RefreshRelayPingLocationLocked();

            if (g_state.sockIf) {
                g_state.sockIf->RunCallbacks();
            }

            ProcessConnectionEventsLocked();
            ProcessAsyncCallsLocked(nowMs);
            ReceiveSteamRelayMessagesLocked();
            MaybeProbeLocalHostLocked(nowMs);

            if (g_state.isHosting && g_state.currentLobbyId != 0) {
                if ((g_state.hostAdvDirty || g_state.hostQr2Dirty || g_state.hostInRaceDirty || g_state.hostBotCountDirty) && (nowMs - g_state.lastHostSyncMs >= 500)) {
                    g_state.lastHostSyncMs = nowMs;
                    PublishHostLobbyMetadataLocked();
                }
            }

            if (g_state.currentLobbyId != 0) {
                SyncLobbySlotsAndPingsLocked(nowMs);
                CheckAntiCheatLocked(nowMs);
                activeSession = true;
            }
        }
        Sleep(activeSession ? 1 : 15);
    }
}

} // namespace

SteamBridge& SteamBridge::Instance() {
    static SteamBridge inst;
    return inst;
}

bool SteamBridge::Initialize() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.running.load()) {
        return true;
    }

    HMODULE steamMod = GetModuleHandleA("steam_api.dll");
    if (!steamMod) {
        LogInfo("SteamBridge: steam_api.dll not loaded.");
        return false;
    }

    using fn_GetHSteamUser_t = HSteamUser(__cdecl*)();
    using fn_FindOrCreateUserIf_t = void*(__cdecl*)(HSteamUser, const char*);

    auto pGetUser = reinterpret_cast<fn_GetHSteamUser_t>(GetProcAddress(steamMod, "SteamAPI_GetHSteamUser"));
    auto pFindIf = reinterpret_cast<fn_FindOrCreateUserIf_t>(GetProcAddress(steamMod, "SteamInternal_FindOrCreateUserInterface"));
    if (!pGetUser || !pFindIf) {
        LogInfo("SteamBridge: required Steam exports missing.");
        return false;
    }

    HSteamUser hUser = pGetUser();
    if (hUser == 0) {
        LogInfo("SteamBridge: hUser == 0 (Steam not initialized).");
        return false;
    }

    g_state.steamMod = steamMod;
    g_state.userIf = static_cast<ISteamUser*>(pFindIf(hUser, STEAMUSER_INTERFACE_VERSION));
    g_state.friendsIf = static_cast<ISteamFriends*>(pFindIf(hUser, STEAMFRIENDS_INTERFACE_VERSION));
    g_state.mmIf = static_cast<ISteamMatchmaking*>(pFindIf(hUser, STEAMMATCHMAKING_INTERFACE_VERSION));
    g_state.sockIf = static_cast<ISteamNetworkingSockets*>(pFindIf(hUser, STEAMNETWORKINGSOCKETS_INTERFACE_VERSION));
    g_state.utilsIf = static_cast<ISteamNetworkingUtils*>(pFindIf(0, STEAMNETWORKINGUTILS_INTERFACE_VERSION));
    g_state.steamUtilsIf = static_cast<ISteamUtils*>(pFindIf(0, STEAMUTILS_INTERFACE_VERSION));
    if (!g_state.steamUtilsIf) {
        g_state.steamUtilsIf = static_cast<ISteamUtils*>(pFindIf(0, "SteamUtils010"));
    }

    if (!g_state.userIf || !g_state.mmIf || !g_state.sockIf || !g_state.utilsIf || !g_state.steamUtilsIf) {
        LogInfo("SteamBridge: one or more Steam interfaces missing!");
        return false;
    }

    g_state.mySteamId = g_state.userIf->GetSteamID().ConvertToUint64();
    if (g_state.friendsIf) {
        const char* name = g_state.friendsIf->GetPersonaName();
        g_state.myPersonaName = name ? name : "Player";
    }
    LoadBanListLocked();

    g_state.utilsIf->InitRelayNetworkAccess();
    g_state.utilsIf->SetGlobalCallback_SteamNetConnectionStatusChanged(&OnConnectionStatusChangedStatic);

    // Register Steam friend invite callbacks dynamically (no static steam_api.lib link needed)
    using fn_RegCb_t = void(__cdecl*)(CCallbackBase*, int);
    auto pRegCb = reinterpret_cast<fn_RegCb_t>(GetProcAddress(steamMod, "SteamAPI_RegisterCallback"));
    if (pRegCb && !g_inviteCbsRegistered) {
        pRegCb(&g_lobbyInviteCb, GameLobbyJoinRequested_t::k_iCallback);
        pRegCb(&g_rpInviteCb, GameRichPresenceJoinRequested_t::k_iCallback);
        g_inviteCbsRegistered = true;
    }

    // Check if game was launched via Steam "Join Game" (+connect_lobby <id>)
    const char* cmdLine = GetCommandLineA();
    if (cmdLine) {
        const char* p = std::strstr(cmdLine, "+connect_lobby");
        if (p) {
            p += 14;
            while (*p == ' ' || *p == '\t') ++p;
            uint64_t lid = _strtoui64(p, nullptr, 10);
            if (lid != 0) {
                g_state.invitedLobbyId = lid;
                g_state.mmIf->RequestLobbyData(CSteamID(lid));
                g_state.disconnectReason = "STEAM INVITE RECEIVED! GO TO ONLINE -> FIND GAME TO JOIN [INVITE] ROOM.";
                LogInfo("SteamBridge: Launch invite detected for lobby %llu", static_cast<unsigned long long>(lid));
            }
        }
    }

    g_state.running.store(true);
    g_state.worker = std::thread(WorkerThreadProc);
    LogInfo("SteamBridge initialized for %s (%llu).",
            g_state.myPersonaName.c_str(),
            static_cast<unsigned long long>(g_state.mySteamId));
    return true;
}

void SteamBridge::Shutdown() {
    g_state.running.store(false);
    g_state.lobbyListInFlight.store(false);
    if (g_state.worker.joinable()) {
        g_state.worker.join();
    }

    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_inviteCbsRegistered && g_state.steamMod) {
        using fn_UnregCb_t = void(__cdecl*)(CCallbackBase*);
        auto pUnregCb = reinterpret_cast<fn_UnregCb_t>(GetProcAddress(g_state.steamMod, "SteamAPI_UnregisterCallback"));
        if (pUnregCb) {
            pUnregCb(&g_lobbyInviteCb);
            pUnregCb(&g_rpInviteCb);
        }
        g_inviteCbsRegistered = false;
    }
    LeaveAndResetSessionLocked();
    if (g_state.probeSock != INVALID_SOCKET) {
        CloseRawSocket(g_state.probeSock);
        g_state.probeSock = INVALID_SOCKET;
    }
    LogInfo("SteamBridge shut down.");
}

void SteamBridge::OnGameSocketsBound(bool has23756, bool has23757) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    bool wasBound = g_state.has23756 || g_state.has23757;
    g_state.has23756 = has23756;
    g_state.has23757 = has23757;
    if (!wasBound && (has23756 || has23757)) {
        g_state.socketsBoundAtMs = GetTickCount();
        g_state.lastProbeSentMs = 0;
        LogInfo("SteamBridge: game network session active (23756=%d, 23757=%d).",
                has23756 ? 1 : 0, has23757 ? 1 : 0);
    }
}

void SteamBridge::OnGameSocketsClosed() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.has23756 || g_state.has23757) {
        LogInfo("SteamBridge: game sockets closed, resetting Steam lobby session.");
    }
    g_state.has23756 = false;
    g_state.has23757 = false;
    g_state.lastProbeSentMs = 0;
    LeaveAndResetSessionLocked();
}

void SteamBridge::OnHostAdvertisementCaptured(const uint8_t* data, int len) {
    if (!data || len < 40) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (!g_state.isHosting) {
        g_state.isHosting = true;
        LogInfo("SteamBridge: HOST mode detected! Room=\"%s\" (adv len=%d)",
                ExtractRoomNameUtf8(data, static_cast<size_t>(len)).c_str(), len);
    }

    std::vector<uint8_t> newAdv(data, data + len);
    if (newAdv != g_state.hostAdvBytes) {
        g_state.hostAdvBytes = std::move(newAdv);
        g_state.hostAdvDirty = true;
    }

    if (g_state.currentLobbyId == 0 && g_state.createLobbyCall == 0 && g_state.mmIf) {
        g_state.createLobbyCall = g_state.mmIf->CreateLobby(k_ELobbyTypePublic, 16);
        LogInfo("SteamBridge: CreateLobby(Public, 16) started (call=%llu)",
                static_cast<unsigned long long>(g_state.createLobbyCall));
    }
}

void SteamBridge::OnHostQr2Heartbeat(const uint8_t* data, int len) {
    if (!data || len <= 5 || data[0] != 0x03) {
        return;
    }
    std::ostringstream oss;
    int pos = 5;
    while (pos < len) {
        if (data[pos] == 0) {
            break;
        }
        int kStart = pos;
        while (pos < len && data[pos] != 0) {
            ++pos;
        }
        if (pos >= len) {
            break;
        }
        std::string key(reinterpret_cast<const char*>(data + kStart), static_cast<size_t>(pos - kStart));
        ++pos; // skip NUL

        int vStart = pos;
        while (pos < len && data[pos] != 0) {
            ++pos;
        }
        if (pos >= len) {
            break;
        }
        std::string val(reinterpret_cast<const char*>(data + vStart), static_cast<size_t>(pos - vStart));
        ++pos; // skip NUL

        if (key == "localip0" || key == "localip1" || key == "localip2" ||
            key == "publicip" || key == "publicport" ||
            key == "natneg" || key == "statechanged" || key == "gamename") {
            continue;
        }
        for (char& ch : val) {
            if (ch == '\r' || ch == '\n') ch = ' ';
        }
        oss << key << '=' << val << '\n';
    }

    std::string serialized = oss.str();
    if (serialized.empty()) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (serialized != g_state.hostQr2Str) {
        bool firstCapture = g_state.hostQr2Str.empty();
        g_state.hostQr2Str = std::move(serialized);
        g_state.hostQr2Dirty = true;
        if (firstCapture) {
            LogInfo("SteamBridge: captured Online QR2 metadata (%zu bytes).", g_state.hostQr2Str.size());
        }
    }
}

void SteamBridge::SetHostInRace(bool inRace) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.hostInRace == inRace) {
        return;
    }
    g_state.hostInRace = inRace;
    g_state.hostInRaceDirty = true;
    LogInfo("SteamBridge: host race state -> %s", inRace ? "IN_RACE" : "IN_LOBBY");
    if (g_state.isHosting && g_state.currentLobbyId != 0 && g_state.mmIf) {
        g_state.mmIf->SetLobbyData(CSteamID(g_state.currentLobbyId), "fo2_in_race", inRace ? "1" : "0");
        g_state.hostInRaceDirty = false;
    }
}

void SteamBridge::SetHostBotCount(int botCount) {
    if (botCount < 0) botCount = 0;
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.hostBotCount == botCount) {
        return;
    }
    g_state.hostBotCount = botCount;
    g_state.hostBotCountDirty = true;
    if (g_state.isHosting && g_state.currentLobbyId != 0 && g_state.mmIf) {
        g_state.mmIf->SetLobbyData(CSteamID(g_state.currentLobbyId), "fo2_bots", std::to_string(botCount).c_str());
        g_state.hostBotCountDirty = false;
    }
}

void SteamBridge::OnClientDiscoveryQuery(const uint8_t* token8) {
    if (!token8) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_state.mutex);
    DWORD nowMs = GetTickCount();
    std::memcpy(g_state.lastClientToken, token8, 8);
    g_state.hasClientToken = true;
    g_state.lastDiscoveryQueryMs = nowMs;

    // Immediately inject any already-cached lobbies so FlatOut 2 receives them fast
    InjectDiscoveredLobbiesLocked();

    if (g_state.mmIf && g_state.lobbyListCall == 0 && (nowMs - g_state.lastLobbyRefreshMs >= 1500)) {
        g_state.lastLobbyRefreshMs = nowMs;
        g_state.injectOnNextLobbyList = true;
        g_state.mmIf->AddRequestLobbyListStringFilter("fo2_ver", "1", k_ELobbyComparisonEqual);
        g_state.mmIf->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
        g_state.mmIf->AddRequestLobbyListResultCountFilter(50);
        g_state.lobbyListCall = g_state.mmIf->RequestLobbyList();
        g_state.lobbyListInFlight.store(g_state.lobbyListCall != 0);
        LogInfo("SteamBridge: RequestLobbyList(Worldwide) triggered.");
    }
}

void SteamBridge::SendToVirtualIp(uint32_t destIpNet, uint16_t destPortHost, const uint8_t* data, int len) {
    if (!data || len <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_state.mutex);
    auto it = g_state.ipToPeerIdx.find(destIpNet);
    if (it == g_state.ipToPeerIdx.end() || it->second >= g_state.peers.size()) {
        // Re-hydrate peer mapping from discoveredLobbies when retrying Join without refreshing the list
        for (const auto& entry : g_state.discoveredLobbies) {
            if (entry.info.virtualIpNet == destIpNet &&
                entry.info.hostSteamId != 0 &&
                entry.info.hostSteamId != g_state.mySteamId) {
                EnsurePeerLocked(entry.info.hostSteamId, entry.info.lobbyId, entry.info.virtualIpNet);
                it = g_state.ipToPeerIdx.find(destIpNet);
                break;
            }
        }
    }
    if (it == g_state.ipToPeerIdx.end() || it->second >= g_state.peers.size()) {
        LogInfo("SteamBridge: SendToVirtualIp unknown ip=%s port=%u",
                FormatIpNet(destIpNet).c_str(), destPortHost);
        return;
    }

    size_t peerIdx = it->second;
    VirtualPeer& peer = g_state.peers[peerIdx];

    if (peer.remoteClosed) {
        if (!peer.remoteClosedLogged) {
            peer.remoteClosedLogged = true;
            LogInfo("SteamBridge: ignoring post-disconnect TX to closed peer %s",
                    FormatIpNet(destIpNet).c_str());
        }
        return;
    }

    // If client hasn't joined this peer's Steam Lobby yet, join it now!
    if (peer.lobbyId != 0 && g_state.currentLobbyId != peer.lobbyId && g_state.pendingJoinLobbyId != peer.lobbyId && g_state.mmIf) {
        if (g_state.currentLobbyId != 0) {
            g_state.mmIf->LeaveLobby(CSteamID(g_state.currentLobbyId));
            g_state.currentLobbyId = 0;
        }
        peer.remoteClosed = false;
        peer.remoteClosedLogged = false;
        g_state.pendingJoinLobbyId = peer.lobbyId;
        g_state.joinLobbyCall = g_state.mmIf->JoinLobby(CSteamID(peer.lobbyId));
        LogInfo("SteamBridge: auto-joining Steam Lobby %llu for virtual ip=%s",
                static_cast<unsigned long long>(peer.lobbyId),
                FormatIpNet(destIpNet).c_str());
    } else if (g_state.currentLobbyId == peer.lobbyId && peer.conn == k_HSteamNetConnection_Invalid) {
        StartConnectToPeerLocked(peerIdx);
    }

    SendPacketOverConnLocked(peer, destPortHost, data, len);
}

bool SteamBridge::IsSelfVirtualIp(uint32_t ipNet) const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (!g_state.isHosting || g_state.currentLobbyId == 0) {
        return false;
    }
    uint32_t selfIpNet = MakeVirtualIpNet(SubnetForLobby(g_state.currentLobbyId), 1);
    return ipNet == selfIpNet;
}

void SteamBridge::RegisterEphemeralRoute(uint32_t destIpNet, uint16_t destPortHost, uint16_t localPortHost, const uint8_t* data, int len) {
    if (localPortHost == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_state.mutex);
    EphemRoute& er = g_ephemRoutes[destIpNet];
    er.localPortHost = localPortHost;
    er.destPortHost = destPortHost;
    er.updatedMs = GetTickCount();
    if (data && len >= 7 && data[0] == 0xFE && data[1] == 0xFD && data[2] == 0x00) {
        std::memcpy(er.qr2Key, data + 3, 4);
        er.hasQr2Key = true;
    }
}

void SteamBridge::BroadcastToLobbyPeers(uint16_t destPortHost, const uint8_t* data, int len) {
    if (!data || len <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.currentLobbyId == 0) {
        return;
    }
    for (auto& peer : g_state.peers) {
        if (peer.lobbyId == g_state.currentLobbyId && peer.conn != k_HSteamNetConnection_Invalid && peer.connConnected) {
            SendPacketOverConnLocked(peer, destPortHost, data, len);
        }
    }
}

bool SteamBridge::ResolveInjectorPort(uint16_t srcPortHost, uint32_t* outVirtualIpNet) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    auto it = g_state.injectPortToIpNet.find(srcPortHost);
    if (it == g_state.injectPortToIpNet.end()) {
        return false;
    }
    if (outVirtualIpNet) {
        *outVirtualIpNet = it->second;
    }
    return true;
}

void SteamBridge::RequestLobbyRefresh() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    DWORD nowMs = GetTickCount();
    if (g_state.mmIf && g_state.lobbyListCall == 0 && (nowMs - g_state.lastLobbyRefreshMs >= 1500)) {
        g_state.lastLobbyRefreshMs = nowMs;
        g_state.injectOnNextLobbyList = false;
        g_state.mmIf->AddRequestLobbyListStringFilter("fo2_ver", "1", k_ELobbyComparisonEqual);
        g_state.mmIf->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
        g_state.mmIf->AddRequestLobbyListResultCountFilter(50);
        g_state.lobbyListCall = g_state.mmIf->RequestLobbyList();
        g_state.lobbyListInFlight.store(g_state.lobbyListCall != 0);
    }
}

std::vector<DiscoveredLobbyInfo> SteamBridge::RefreshOnlineLobbiesAndSnapshot(uint32_t maxWaitMs) {
    {
        std::lock_guard<std::mutex> lock(g_state.mutex);
        DWORD nowMs = GetTickCount();
        if (g_state.mmIf && g_state.lobbyListCall == 0 &&
            (nowMs - g_state.lastLobbyRefreshMs >= 800 || g_state.discoveredLobbies.empty())) {
            g_state.lastLobbyRefreshMs = nowMs;
            g_state.injectOnNextLobbyList = false;
            g_state.mmIf->AddRequestLobbyListStringFilter("fo2_ver", "1", k_ELobbyComparisonEqual);
            g_state.mmIf->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
            g_state.mmIf->AddRequestLobbyListResultCountFilter(50);
            g_state.lobbyListCall = g_state.mmIf->RequestLobbyList();
            g_state.lobbyListInFlight.store(g_state.lobbyListCall != 0);
            LogInfo("SteamBridge: Online RequestLobbyList(Worldwide) triggered.");
        }
    }

    DWORD waitStart = GetTickCount();
    while (g_state.running.load() && g_state.lobbyListInFlight.load()) {
        if (GetTickCount() - waitStart >= maxWaitMs) {
            break;
        }
        Sleep(20);
    }

    std::lock_guard<std::mutex> lock(g_state.mutex);
    std::vector<DiscoveredLobbyInfo> out;
    out.reserve(g_state.discoveredLobbies.size() + 1);
    bool selfIncluded = false;
    for (auto& e : g_state.discoveredLobbies) {
        if (e.info.hostSteamId != 0 && e.info.hostSteamId != g_state.mySteamId) {
            EnsurePeerLocked(e.info.hostSteamId, e.info.lobbyId, e.info.virtualIpNet);
        }
        if (e.info.hostSteamId == g_state.mySteamId && !e.info.qr2Fields.empty()) {
            selfIncluded = true;
        }
        int ping = EstimatePingFromLocLocked(e.pingLocStr);
        if (ping >= 0) {
            e.info.pingMs = ping;
        }
        out.push_back(e.info);
    }

    // Ensure the local Online Host's own room is always present for GameSpySession's 60-second
    // SB2 `hostkey=...` self-check (0x00517DD1 -> 0x00518C70), even if Steam's RequestLobbyList
    // index hasn't caught up yet or momentarily times out.
    if (!selfIncluded && g_state.isHosting && !g_state.hostQr2Str.empty() && g_state.mySteamId != 0) {
        DiscoveredLobbyInfo selfInfo{};
        selfInfo.lobbyId = g_state.currentLobbyId != 0 ? g_state.currentLobbyId : g_state.mySteamId;
        selfInfo.hostSteamId = g_state.mySteamId;
        selfInfo.virtualIpNet = MakeVirtualIpNet(SubnetForLobby(selfInfo.lobbyId), 1);
        selfInfo.roomName = !g_state.hostAdvBytes.empty()
                                ? ExtractRoomNameUtf8(g_state.hostAdvBytes.data(), g_state.hostAdvBytes.size())
                                : g_state.myPersonaName;
        selfInfo.pingMs = 0;
        selfInfo.memberCount = (std::max)(1, static_cast<int>(g_state.slotOrder.size()));
        selfInfo.botCount = g_state.hostBotCount;
        selfInfo.maxMembers = 16;
        selfInfo.inRace = g_state.hostInRace;
        ParseQr2KvText(g_state.hostQr2Str.c_str(), selfInfo.qr2Fields);
        out.push_back(std::move(selfInfo));
    }

    return out;
}

std::vector<DiscoveredLobbyInfo> SteamBridge::GetDiscoveredLobbiesSnapshot() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    std::vector<DiscoveredLobbyInfo> out;
    out.reserve(g_state.discoveredLobbies.size());
    for (const auto& e : g_state.discoveredLobbies) {
        out.push_back(e.info);
    }
    return out;
}

bool SteamBridge::GetMenuOnlineStats(int* outOnlineRooms, int* outOnlinePlayers, int* outLanRooms, int* outLanPlayers, bool* outReady) {
    if (outOnlineRooms) *outOnlineRooms = 0;
    if (outOnlinePlayers) *outOnlinePlayers = 0;
    if (outLanRooms) *outLanRooms = 0;
    if (outLanPlayers) *outLanPlayers = 0;
    if (outReady) *outReady = false;

    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (!g_state.running.load() || !g_state.mmIf) {
        return false;
    }

    const DWORD nowMs = GetTickCount();
    const bool firstQuery = (g_state.lastLobbyRefreshMs == 0);
    if (!g_state.isHosting && g_state.currentLobbyId == 0 && g_state.lobbyListCall == 0 &&
        (firstQuery || (nowMs - g_state.lastLobbyRefreshMs >= 15000))) {
        g_state.lastLobbyRefreshMs = nowMs;
        g_state.mmIf->AddRequestLobbyListStringFilter("fo2_ver", "1", k_ELobbyComparisonEqual);
        g_state.mmIf->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
        g_state.mmIf->AddRequestLobbyListResultCountFilter(50);
        g_state.lobbyListCall = g_state.mmIf->RequestLobbyList();
        g_state.lobbyListInFlight.store(g_state.lobbyListCall != 0);
    }

    const bool ready = (g_state.lastLobbyListCompletedMs != 0);
    int onlineRooms = 0, onlinePlayers = 0;
    int lanRooms = 0, lanPlayers = 0;
    for (const auto& e : g_state.discoveredLobbies) {
        int members = (e.info.memberCount > 0) ? e.info.memberCount : 1;
        if (!e.info.qr2Fields.empty()) {
            ++onlineRooms;
            onlinePlayers += members;
        } else {
            ++lanRooms;
            lanPlayers += members;
        }
    }
    if (outOnlineRooms) *outOnlineRooms = onlineRooms;
    if (outOnlinePlayers) *outOnlinePlayers = onlinePlayers;
    if (outLanRooms) *outLanRooms = lanRooms;
    if (outLanPlayers) *outLanPlayers = lanPlayers;
    if (outReady) *outReady = ready;
    return true;
}

std::vector<LobbyPlayerInfo> SteamBridge::GetLobbyPlayersSnapshot() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    return g_state.playersSnapshot;
}

bool SteamBridge::IsRelayReady() const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    return g_state.relayReady;
}

bool SteamBridge::IsHosting() const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    return g_state.isHosting;
}

bool SteamBridge::IsInLobby() const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    return g_state.currentLobbyId != 0;
}

std::string SteamBridge::GetCurrentRoomName() const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.isHosting && !g_state.hostAdvBytes.empty()) {
        return ExtractRoomNameUtf8(g_state.hostAdvBytes.data(), g_state.hostAdvBytes.size());
    }
    if (g_state.currentLobbyId != 0 && g_state.mmIf) {
        const char* name = g_state.mmIf->GetLobbyData(CSteamID(g_state.currentLobbyId), "fo2_name");
        if (name && name[0]) return name;
    }
    return {};
}

int SteamBridge::GetCurrentLobbyPingMs() const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.isHosting) {
        return 0;
    }
    for (const auto& p : g_state.playersSnapshot) {
        if (p.isSelf && p.pingMs >= 0) {
            return p.pingMs;
        }
    }
    return -1;
}

std::string SteamBridge::PopJoinNotice() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.joinNotices.empty()) {
        return {};
    }
    std::string msg = std::move(g_state.joinNotices.front());
    g_state.joinNotices.pop_front();
    return msg;
}

int SteamBridge::GetExpectedHumanCount() const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (!g_state.isHosting || g_state.currentLobbyId == 0) {
        return 1;
    }
    std::unordered_set<uint64_t> remoteHumans;
    if (g_state.mmIf) {
        CSteamID lobby(g_state.currentLobbyId);
        int n = g_state.mmIf->GetNumLobbyMembers(lobby);
        for (int i = 0; i < n; ++i) {
            uint64_t sid = g_state.mmIf->GetLobbyMemberByIndex(lobby, i).ConvertToUint64();
            if (sid != 0 && sid != g_state.mySteamId && !IsBannedLocked(sid)) {
                remoteHumans.insert(sid);
            }
        }
    }
    for (const auto& peer : g_state.peers) {
        if (peer.steamId != 0 && peer.steamId != g_state.mySteamId &&
            peer.conn != k_HSteamNetConnection_Invalid && !peer.remoteClosed &&
            !IsBannedLocked(peer.steamId)) {
            remoteHumans.insert(peer.steamId);
        }
    }
    return 1 + static_cast<int>(remoteHumans.size());
}

std::string SteamBridge::PopDisconnectReason() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.disconnectReason.empty()) {
        return {};
    }
    std::string msg = std::move(g_state.disconnectReason);
    g_state.disconnectReason.clear();
    return msg;
}

bool SteamBridge::OpenSteamInviteDialog() {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (!g_state.friendsIf || g_state.currentLobbyId == 0) {
        return false;
    }
    g_state.friendsIf->ActivateGameOverlayInviteDialog(CSteamID(g_state.currentLobbyId));
    LogInfo("SteamBridge: Opened Steam invite overlay for lobby %llu",
            static_cast<unsigned long long>(g_state.currentLobbyId));
    return true;
}

void SteamBridge::ForceDisconnectForAntiCheat(const char* reason) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.currentLobbyId == 0 && g_state.peers.empty()) {
        return;
    }
    LeaveAndResetSessionLocked();
    g_state.disconnectReason = (reason && reason[0]) ? reason : "ANTI-CHEAT: DISCONNECTED FROM MULTIPLAYER.";
    LogInfo("SteamBridge: ForceDisconnectForAntiCheat -> %s", g_state.disconnectReason.c_str());
}

bool SteamBridge::KickPeerByNameOrSlot(const std::string& query, std::string* outName, uint64_t* outSteamId) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (!g_state.isHosting) {
        return false;
    }
    uint64_t sid = 0;
    std::string name;
    if (!FindModerationPeerLocked(query, &sid, &name)) {
        return false;
    }
    DisconnectPeerLocked(sid, kCloseReasonKicked, "Kicked by host");
    LogInfo("SteamBridge: Host kicked %s (steamId=%llu)", name.c_str(), static_cast<unsigned long long>(sid));
    if (outName) *outName = name;
    if (outSteamId) *outSteamId = sid;
    return true;
}

bool SteamBridge::BanPeerByNameOrSlot(const std::string& query, std::string* outName, uint64_t* outSteamId) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (!g_state.isHosting) {
        return false;
    }
    uint64_t sid = 0;
    std::string name;
    if (!FindModerationPeerLocked(query, &sid, &name)) {
        return false;
    }
    if (sid == 0 || sid == g_state.mySteamId || sid == kProtectedAuthorSteamId) {
        return false;
    }
    g_state.bannedPeers[sid] = name;
    SaveBanListLocked();
    DisconnectPeerLocked(sid, kCloseReasonBanned, "Banned by host");
    LogInfo("SteamBridge: Host banned %s (steamId=%llu)", name.c_str(), static_cast<unsigned long long>(sid));
    if (outName) *outName = name;
    if (outSteamId) *outSteamId = sid;
    return true;
}

bool SteamBridge::UnbanByQuery(const std::string& query, std::string* outRemoved) {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    std::string q = query;
    size_t qs = q.find_first_not_of(" \t\r\n");
    if (qs == std::string::npos) return false;
    size_t qe = q.find_last_not_of(" \t\r\n");
    q = q.substr(qs, qe - qs + 1);
    if (q.empty()) return false;

    std::string qLow = ToLowerStr(q);
    if (qLow == "all") {
        if (g_state.bannedPeers.empty()) return false;
        size_t cnt = g_state.bannedPeers.size();
        g_state.bannedPeers.clear();
        SaveBanListLocked();
        LogInfo("SteamBridge: Host cleared all %u ban(s).", static_cast<unsigned>(cnt));
        if (outRemoved) *outRemoved = "all (" + std::to_string(cnt) + ")";
        return true;
    }

    // Build stable sorted list matching GetBanListSnapshot() so #1, #2, ... match /bans
    std::vector<std::pair<uint64_t, std::string>> sorted(g_state.bannedPeers.begin(), g_state.bannedPeers.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    // Strip optional leading '#' for index lookup (e.g. "/unban #1" or "/unban 1")
    std::string numPart = (!q.empty() && q[0] == '#') ? q.substr(1) : q;
    bool allDigits = !numPart.empty();
    for (char c : numPart) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            allDigits = false;
            break;
        }
    }
    uint64_t qNum = allDigits ? _strtoui64(numPart.c_str(), nullptr, 10) : 0;

    // 1. Short list index (#1..#N from /bans)
    if (allDigits && qNum >= 1 && qNum <= sorted.size()) {
        uint64_t sid = sorted[static_cast<size_t>(qNum - 1)].first;
        std::string nm = sorted[static_cast<size_t>(qNum - 1)].second;
        g_state.bannedPeers.erase(sid);
        SaveBanListLocked();
        std::string removed = "#" + std::to_string(qNum) + " " + nm;
        LogInfo("SteamBridge: Host unbanned %s (%llu)", nm.c_str(), static_cast<unsigned long long>(sid));
        if (outRemoved) *outRemoved = removed;
        return true;
    }

    // 2. Exact SteamID64 or name substring match
    for (const auto& entry : sorted) {
        if ((allDigits && qNum > 1000000ULL && entry.first == qNum) ||
            ToLowerStr(entry.second).find(qLow) != std::string::npos) {
            std::string removed = entry.second;
            LogInfo("SteamBridge: Host unbanned %s (%llu)", entry.second.c_str(),
                    static_cast<unsigned long long>(entry.first));
            g_state.bannedPeers.erase(entry.first);
            SaveBanListLocked();
            if (outRemoved) *outRemoved = removed;
            return true;
        }
    }
    return false;
}

std::vector<std::pair<uint64_t, std::string>> SteamBridge::GetBanListSnapshot() const {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    std::vector<std::pair<uint64_t, std::string>> out(g_state.bannedPeers.begin(), g_state.bannedPeers.end());
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

} // namespace fo2mp
