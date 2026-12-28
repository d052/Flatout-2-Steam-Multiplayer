#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fo2mp {

struct DiscoveredLobbyInfo {
    uint64_t lobbyId = 0;
    uint64_t hostSteamId = 0;
    uint32_t virtualIpNet = 0;
    std::string roomName;
    int pingMs = -1;
    int memberCount = 1;
    int botCount = 0;
    int maxMembers = 8;
    bool inRace = false;
    std::vector<std::pair<std::string, std::string>> qr2Fields;
};

struct LobbyPlayerInfo {
    uint64_t steamId = 0;
    uint32_t virtualIpNet = 0;
    std::string name;
    int pingMs = -1;
    float quality = -1.0f;
    bool isHost = false;
    bool isSelf = false;
};

class SteamBridge {
public:
    static SteamBridge& Instance();

    bool Initialize();
    void Shutdown();

    // Called by Winsock hooks when game binds/closes 23756 & 23757
    void OnGameSocketsBound(bool has23756, bool has23757);
    void OnGameSocketsClosed();

    // Called when FlatOut2.exe replies to our internal FO2MP001 probe
    void OnHostAdvertisementCaptured(const uint8_t* data, int len);

    // Called when FlatOut2.exe sends a GameSpy QR2 heartbeat (0x03 ...) to 127.0.0.1:27900
    void OnHostQr2Heartbeat(const uint8_t* data, int len);

    // Called from Session hooks to publish whether the host is currently racing (not joinable in lobby)
    void SetHostInRace(bool inRace);

    // Called from bot manager to publish active AI bot count in the host's lobby
    void SetHostBotCount(int botCount);

    // Called when FlatOut2.exe broadcasts a 36-byte FO14 search query
    void OnClientDiscoveryQuery(const uint8_t* token8);

    // Send packet to a virtual 10.240.x.x peer over Steam Relay
    void SendToVirtualIp(uint32_t destIpNet, uint16_t destPortHost, const uint8_t* data, int len);

    // Returns true if ipNet belongs to the local host's own active Steam lobby
    bool IsSelfVirtualIp(uint32_t ipNet) const;

    // Track an unbound/ephemeral client socket querying destIpNet:destPortHost so relay replies can route back
    void RegisterEphemeralRoute(uint32_t destIpNet, uint16_t destPortHost, uint16_t localPortHost, const uint8_t* data, int len);

    // Broadcast packet on 23756/23757 to all connected lobby peers
    void BroadcastToLobbyPeers(uint16_t destPortHost, const uint8_t* data, int len);

    // Resolve loopback injector port -> virtual IP (network byte order)
    bool ResolveInjectorPort(uint16_t srcPortHost, uint32_t* outVirtualIpNet);

    // Snapshot for UI / diagnostics / Online SB2 master server
    void RequestLobbyRefresh();
    bool GetMenuOnlineStats(int* outOnlineRooms, int* outOnlinePlayers, int* outLanRooms, int* outLanPlayers, bool* outReady);
    std::vector<DiscoveredLobbyInfo> RefreshOnlineLobbiesAndSnapshot(uint32_t maxWaitMs);
    std::vector<DiscoveredLobbyInfo> GetDiscoveredLobbiesSnapshot();
    std::vector<LobbyPlayerInfo> GetLobbyPlayersSnapshot();
    bool IsRelayReady() const;
    bool IsHosting() const;
    bool IsInLobby() const;
    std::string GetCurrentRoomName() const;
    int GetCurrentLobbyPingMs() const;
    int GetExpectedHumanCount() const;
    std::string PopJoinNotice();
    std::string PopDisconnectReason();
    bool OpenSteamInviteDialog();
    void ForceDisconnectForAntiCheat(const char* reason);

    // Host kick/ban moderation (persisted in fo2mp_bans.txt by SteamID64)
    bool KickPeerByNameOrSlot(const std::string& query, std::string* outName, uint64_t* outSteamId);
    bool BanPeerByNameOrSlot(const std::string& query, std::string* outName, uint64_t* outSteamId);
    bool UnbanByQuery(const std::string& query, std::string* outRemoved);
    std::vector<std::pair<uint64_t, std::string>> GetBanListSnapshot() const;

private:
    SteamBridge() = default;
    ~SteamBridge() = default;
    SteamBridge(const SteamBridge&) = delete;
    SteamBridge& operator=(const SteamBridge&) = delete;
};

} // namespace fo2mp
