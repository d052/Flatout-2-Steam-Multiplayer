#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "bot_manager.h"
#include "logger.h"
#include "steam_bridge.h"
#include "update_checker.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace fo2mp {
namespace {

// ============================================================================
// Verified Steam FlatOut2.exe addresses & constants (x86 Win32, ImageBase 0x400000)
// ============================================================================

constexpr uintptr_t kAddr_GameFlowPtr                = 0x008E8410;
constexpr uintptr_t kAddr_EventManagerPtr            = 0x008E8414;
constexpr uintptr_t kAddr_NetworkManagerPtr          = 0x008E841C;
constexpr uintptr_t kAddr_NetworkObjPtr              = 0x008DA62C;
constexpr uintptr_t kAddr_SessionPtr                 = 0x008DA638;
constexpr uintptr_t kAddr_IngameHudPtr               = 0x008DA5E0;

constexpr uintptr_t kAddr_EventManager_QueueEvent    = 0x00457F00;
constexpr uintptr_t kAddr_CarSkinDamaged_AiJne       = 0x0042FCB2; // 75 13 -> EB 13 (use skin%i_damaged.tga in MP)
constexpr uintptr_t kAddr_CarSkinNormal_AiJne        = 0x00430FC1; // 75 13 -> EB 13 (use skin%d.tga in MP)
constexpr uintptr_t kAddr_GameFlow_CreatePlayers     = 0x0045DA40;
constexpr uintptr_t kAddr_ApplyCarUpgrades           = 0x004682A0;
constexpr uintptr_t kAddr_DerbyScoreManager_EndRace  = 0x0047B670;
constexpr uintptr_t kAddr_RaceScoreManager_OnEvent   = 0x0047D4A0;
constexpr uintptr_t kAddr_RaceScoreManager_Update    = 0x0047D540;
constexpr uintptr_t kAddr_RaceScoreManager_EndRace   = 0x0047D690;
constexpr uintptr_t kAddr_CreateReplicatedPlayer     = 0x004DDFD0;
constexpr uintptr_t kAddr_NetPlayerHost_OnStart      = 0x004DE960;
constexpr uintptr_t kAddr_NetPlayerHost_Shutdown     = 0x004DF2D0;
constexpr uintptr_t kAddr_NetPlayerHost_UpdateNet    = 0x004DF630;
constexpr uintptr_t kAddr_SendReplPacket             = 0x004E7610;
constexpr uintptr_t kAddr_Session_Update             = 0x004EE390;
constexpr uintptr_t kAddr_Session_DeleteSession      = 0x004EEAB0;
constexpr uintptr_t kAddr_Session_StartRace          = 0x004EF5E0;
constexpr uintptr_t kAddr_Session_DeletePlayerByPtr  = 0x004F04D0;
constexpr uintptr_t kAddr_ReplPlayer_Callback        = 0x004F34D0;
constexpr uintptr_t kAddr_ReplList_Insert            = 0x004F5840;
constexpr uintptr_t kAddr_Keyboard_EnqueueKeyEvent   = 0x00550350;

// Lua 5.1 C API (compiled with lua_Number = float!)
constexpr int kLuaGlobalsIndex                       = -10002; // 0xFFFFD8EE
constexpr uintptr_t kAddr_lua_gettop                 = 0x005B3C70;
constexpr uintptr_t kAddr_lua_type                   = 0x005B4070;
constexpr uintptr_t kAddr_lua_tonumber               = 0x005B4300;
constexpr uintptr_t kAddr_lua_tointeger              = 0x005B4350;
constexpr uintptr_t kAddr_lua_toboolean              = 0x005B43B0;
constexpr uintptr_t kAddr_lua_tolstring              = 0x005B4400;
constexpr uintptr_t kAddr_lua_pushnumber             = 0x005B46A0;
constexpr uintptr_t kAddr_lua_pushcclosure           = 0x005B48A0;
constexpr uintptr_t kAddr_lua_pushboolean            = 0x005B49C0;
constexpr uintptr_t kAddr_lua_setfield               = 0x005B4E70;
constexpr uintptr_t kAddr_lua_load                   = 0x005B53B0;

// Struct offsets
constexpr size_t kOff_GameFlow_Mode                  = 0x464;
constexpr size_t kOff_GameFlow_GameRules             = 0x4AC;
constexpr size_t kOff_GameFlow_PlayerInfo            = 0x5F4;
constexpr size_t kStride_PlayerInfo                  = 0x44;
constexpr size_t kOff_GameFlow_PlayerHost            = 0x9B8;
constexpr size_t kOff_GameFlow_CarUpgradesTable      = 0x13A4;

constexpr size_t kOff_PlayerHost_AllBegin            = 0x14;
constexpr size_t kOff_PlayerHost_AllEnd              = 0x18;
constexpr size_t kOff_PlayerHost_LocalBegin          = 0x20;
constexpr size_t kOff_PlayerHost_LocalEnd            = 0x24;
constexpr size_t kOff_PlayerHost_LocalCap            = 0x28;

constexpr size_t kOff_Player_Upgrades                = 0x2E0;
constexpr size_t kOff_Player_Car                     = 0x340;
constexpr size_t kOff_Player_CarSkin                 = 0x344;
constexpr size_t kOff_Player_CharType                = 0x34C;
constexpr size_t kOff_Player_CharSkin                = 0x350;
constexpr size_t kOff_Player_PlayerId                = 0x368;
constexpr size_t kOff_Player_Type                    = 0x36C;
constexpr size_t kOff_Player_NetworkId               = 0x6BC;

constexpr size_t kOff_NetMgr_LocalPeerId             = 0x64;
constexpr size_t kOff_NetMgr_ReplRegistry            = 0xD8;
constexpr size_t kOff_NetMgr_Transport               = 0x124;

constexpr size_t kOff_ReplReg_ObjectsBegin           = 0x00;
constexpr size_t kOff_ReplReg_ObjectsEnd             = 0x04;
constexpr size_t kOff_ReplReg_NextNetId              = 0x148;
constexpr size_t kOff_ReplReg_OwnerByte              = 0x14C;
constexpr size_t kOff_ReplReg_Disabled               = 0x150;

constexpr size_t kOff_Session_LocalPlayersBegin      = 0x04;
constexpr size_t kOff_Session_LocalPlayersEnd        = 0x08;
constexpr size_t kOff_Session_ReplSessionPtr         = 0x20;
constexpr size_t kOff_Session_Flags                  = 0x216C;

constexpr size_t kOff_RS_Dirty                       = 0x94;
constexpr size_t kOff_RS_MaxPublicSlots              = 0x128;
constexpr size_t kOff_RS_FilledPublicSlots           = 0x138;
constexpr size_t kOff_RS_MaxPrivateSlots             = 0x148;
constexpr size_t kOff_RS_PlayersList                 = 0x208;
constexpr size_t kOff_RS_PlayersVecBegin             = 0x820;
constexpr size_t kOff_RS_PlayersVecEnd               = 0x824;

constexpr size_t kOff_RP_Dirty                       = 0x94;
constexpr size_t kOff_RP_NetId                       = 0x96;
constexpr size_t kOff_RP_CbUserData                  = 0x98;
constexpr size_t kOff_RP_CbFunc                      = 0x9C;
constexpr size_t kOff_RP_RefCount                    = 0xA0;
constexpr size_t kOff_RP_Registry                    = 0xA4;
constexpr size_t kOff_RP_PeerId                      = 0xA8;  // +0x04 dirty, +0x0C uint32
constexpr size_t kOff_RP_UId                         = 0xB8;  // +0x04 dirty, +0x10 uint64
constexpr size_t kOff_RP_Primary                     = 0xD0;  // +0x04 dirty, +0x0C uint8
constexpr size_t kOff_RP_Valid                       = 0xF0;  // +0x04 dirty, +0x0C uint8
constexpr size_t kOff_RP_Status                      = 0x1E8; // +0x04 dirty, +0x0C int32
constexpr size_t kOff_RP_Flags                       = 0x274; // bit 1 (0x02) = IsLocal

constexpr int kMaxSlots = 8;

// ============================================================================
// Function pointer types
// ============================================================================

using lua_State = void;
using lua_CFunction = int(__cdecl*)(lua_State*);
using lua_Reader = const char*(__cdecl*)(lua_State*, void*, size_t*);

using fn_lua_gettop_t       = int(__cdecl*)(lua_State*);
using fn_lua_type_t         = int(__cdecl*)(lua_State*, int);
using fn_lua_tonumber_t     = float(__cdecl*)(lua_State*, int);
using fn_lua_tointeger_t    = int(__cdecl*)(lua_State*, int);
using fn_lua_toboolean_t    = int(__cdecl*)(lua_State*, int);
using fn_lua_tolstring_t    = const char*(__cdecl*)(lua_State*, int, size_t*);
using fn_lua_pushnumber_t   = void(__cdecl*)(lua_State*, float);
using fn_lua_pushcclosure_t = void(__cdecl*)(lua_State*, lua_CFunction, int);
using fn_lua_pushboolean_t  = void(__cdecl*)(lua_State*, int);
using fn_lua_setfield_t     = void(__cdecl*)(lua_State*, int, const char*);
using fn_lua_load_t         = int(__cdecl*)(lua_State*, lua_Reader, void*, const char*);

using fn_GameFlow_CreatePlayers_t    = void(__stdcall*)(void* gf);
using fn_ApplyCarUpgrades_t          = void(__stdcall*)(void* upgradesTable, int carId, float frac, void* outUpgrades);
using fn_RaceScoreManager_OnEvent_t  = void(__fastcall*)(void* self, void* edx, const void* ev);
using fn_RaceScoreManager_Update_t   = void(__fastcall*)(void* self, void* edx, int32_t raceTimeMs);
using fn_RaceScoreManager_EndRace_t  = void(__fastcall*)(void* self, void* edx, int32_t arg);
using fn_CreateReplicatedPlayer_t    = void*(__cdecl*)();
using fn_NetPlayerHost_OnStart_t     = void(__fastcall*)(void* self, void* edx, int arg);
using fn_NetPlayerHost_Shutdown_t    = void(__fastcall*)(void* self, void* edx);
using fn_NetPlayerHost_UpdateNet_t   = void(__stdcall*)(void* self);
using fn_SendReplPacket_t            = void(__thiscall*)(void* transport, const void* pkt, int peerFilter);
using fn_Session_Update_t            = uint8_t(__fastcall*)(void* self, void* edx, int dt);
using fn_Session_DeleteSession_t     = void(__fastcall*)(void* self, void* edx);
using fn_Session_StartRace_t         = void(__fastcall*)(void* self, void* edx);
using fn_Session_DeletePlayerByPtr_t = void(__stdcall*)(void* sess, void* rp);

// ============================================================================
// Globals & Original Trampolines
// ============================================================================

fn_lua_load_t                 g_orig_lua_load = nullptr;
fn_GameFlow_CreatePlayers_t   g_orig_GameFlow_CreatePlayers = nullptr;
fn_RaceScoreManager_OnEvent_t g_orig_RaceScoreManager_OnEvent = nullptr;
fn_RaceScoreManager_Update_t  g_orig_RaceScoreManager_Update = nullptr;
fn_RaceScoreManager_EndRace_t g_orig_RaceScoreManager_EndRace = nullptr;
fn_RaceScoreManager_EndRace_t g_orig_DerbyScoreManager_EndRace = nullptr;
fn_NetPlayerHost_OnStart_t    g_orig_NetPlayerHost_OnStart = nullptr;
fn_NetPlayerHost_Shutdown_t   g_orig_NetPlayerHost_Shutdown = nullptr;
fn_NetPlayerHost_UpdateNet_t  g_orig_NetPlayerHost_UpdateNet = nullptr;
fn_Session_Update_t           g_orig_Session_Update = nullptr;
fn_Session_DeleteSession_t    g_orig_Session_DeleteSession = nullptr;
fn_Session_StartRace_t        g_orig_Session_StartRace = nullptr;

std::atomic<bool> g_botHooksInstalled{false};
std::mutex g_botMutex;
std::vector<void*> g_bots;
int g_desiredBots = 0;
int g_desiredBotSkill = 2; // 1=EASY, 2=NORMAL, 3=HARD, 4=PRO
uint64_t g_nextBotUid = 0x464F32424F540001ULL; // "FO2BOT\0\1"

// Race-end grace timer when all humans finished/DNF'd and only AI bots remain on track
int32_t g_allHumansDoneTimeMs = -1;
bool g_forcedBotDnfSent = false;
constexpr int32_t kBotFinishGraceMs = 15000;
bool g_mpBotSkinPatchActive = false;

bool PatchByte(uintptr_t addr, uint8_t expected, uint8_t value) {
    auto* ptr = reinterpret_cast<uint8_t*>(addr);
    if (*ptr == value) {
        return true;
    }
    if (*ptr != expected) {
        return false;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(ptr, 1, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    *ptr = value;
    FlushInstructionCache(GetCurrentProcess(), ptr, 1);
    DWORD unused = 0;
    VirtualProtect(ptr, 1, oldProt, &unused);
    return true;
}

// In FlatOut 2, only singleplayer AI-assigned cars have skinai1.tga / skinai1_damaged.tga.
// Player-only & bonus cars only have skin1.tga / skin1_damaged.tga (which remote clients also use
// since bots have PLAYERTYPE_REMOTE there). Toggle the two JNE -> JMP branches while in MP with bots,
// and restore them for Singleplayer so Career AI liveries remain untouched.
void SetMultiplayerBotSkinPatch(bool enable) {
    if (g_mpBotSkinPatchActive == enable) {
        return;
    }
    const uint8_t expected = enable ? 0x75 : 0xEB;
    const uint8_t value    = enable ? 0xEB : 0x75;
    const bool ok1 = PatchByte(kAddr_CarSkinDamaged_AiJne, expected, value);
    const bool ok2 = PatchByte(kAddr_CarSkinNormal_AiJne, expected, value);
    if (ok1 && ok2) {
        g_mpBotSkinPatchActive = enable;
        LogInfo("[BOTS] MP bot skin texture patch %s (skin%%d.tga instead of skinai%%d.tga).",
                enable ? "ENABLED" : "RESTORED");
    } else {
        LogInfo("[BOTS] MP bot skin texture patch failed (enable=%d ok1=%d ok2=%d).",
                enable ? 1 : 0, ok1 ? 1 : 0, ok2 ? 1 : 0);
    }
}

// ============================================================================
// Low-level memory & engine helpers
// ============================================================================

inline uint8_t* GetSession() {
    return *reinterpret_cast<uint8_t**>(kAddr_SessionPtr);
}

inline uint8_t* GetNetworkManager() {
    return *reinterpret_cast<uint8_t**>(kAddr_NetworkManagerPtr);
}

inline uint8_t* GetGameFlow() {
    return *reinterpret_cast<uint8_t**>(kAddr_GameFlowPtr);
}

bool CheckBytes(uintptr_t addr, const uint8_t* expected, size_t len) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = mbi.Protect & 0xFF;
    if (prot == PAGE_NOACCESS || prot == PAGE_GUARD) {
        return false;
    }
    return std::memcmp(reinterpret_cast<const void*>(addr), expected, len) == 0;
}

bool IsSupportedSteamFlatOut2() {
    static const uint8_t sig_lua_load[6]         = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18};
    static const uint8_t sig_create_players[6]   = {0x83, 0xEC, 0x0C, 0x53, 0x55, 0x8B};
    static const uint8_t sig_update_net[6]       = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};
    static const uint8_t sig_session_update[6]   = {0x83, 0xEC, 0x40, 0x53, 0x8B, 0xD9};
    static const uint8_t sig_repl_insert[6]      = {0x83, 0xEC, 0x18, 0x53, 0x55, 0x8B};
    static const uint8_t sig_del_player[6]       = {0x53, 0x56, 0x8B, 0x74, 0x24, 0x0C};
    static const uint8_t sig_rsm_onevent[6]      = {0x56, 0x8B, 0x74, 0x24, 0x08, 0x57};
    static const uint8_t sig_rsm_update[6]       = {0x8B, 0x44, 0x24, 0x04, 0x83, 0xEC};
    static const uint8_t sig_rsm_endrace[6]      = {0x83, 0xEC, 0x08, 0x56, 0x57, 0x8B};
    static const uint8_t sig_dsm_endrace[6]      = {0x8B, 0x44, 0x24, 0x04, 0x56, 0x57};
    static const uint8_t sig_queue_event[6]      = {0x83, 0xEC, 0x24, 0x53, 0x56, 0x57};
    static const uint8_t sig_skin_ai_cmp[9]      = {0x83, 0xB8, 0x6C, 0x03, 0x00, 0x00, 0x04, 0x75, 0x13};

    return CheckBytes(kAddr_lua_load, sig_lua_load, sizeof(sig_lua_load)) &&
           CheckBytes(kAddr_GameFlow_CreatePlayers, sig_create_players, sizeof(sig_create_players)) &&
           CheckBytes(kAddr_NetPlayerHost_UpdateNet, sig_update_net, sizeof(sig_update_net)) &&
           CheckBytes(kAddr_Session_Update, sig_session_update, sizeof(sig_session_update)) &&
           CheckBytes(kAddr_ReplList_Insert, sig_repl_insert, sizeof(sig_repl_insert)) &&
           CheckBytes(kAddr_Session_DeletePlayerByPtr, sig_del_player, sizeof(sig_del_player)) &&
           CheckBytes(kAddr_RaceScoreManager_OnEvent, sig_rsm_onevent, sizeof(sig_rsm_onevent)) &&
           CheckBytes(kAddr_RaceScoreManager_Update, sig_rsm_update, sizeof(sig_rsm_update)) &&
           CheckBytes(kAddr_RaceScoreManager_EndRace, sig_rsm_endrace, sizeof(sig_rsm_endrace)) &&
           CheckBytes(kAddr_DerbyScoreManager_EndRace, sig_dsm_endrace, sizeof(sig_dsm_endrace)) &&
           CheckBytes(kAddr_EventManager_QueueEvent, sig_queue_event, sizeof(sig_queue_event)) &&
           CheckBytes(kAddr_CarSkinDamaged_AiJne - 7, sig_skin_ai_cmp, sizeof(sig_skin_ai_cmp)) &&
           CheckBytes(kAddr_CarSkinNormal_AiJne - 7, sig_skin_ai_cmp, sizeof(sig_skin_ai_cmp));
}

#pragma pack(push, 1)
struct ReplSmartRef {
    void* ptr;
    uint16_t netId;
    uint8_t flag;
    uint8_t pad;
    void* registry;
};
#pragma pack(pop)
static_assert(sizeof(ReplSmartRef) == 12, "ReplSmartRef must be 12 bytes");

struct ReplListIter {
    void* listPtr;
    uint32_t index;
};

// Calls 0x004F5840 (__usercall: eax = &iter, ecx = &smartRef, stack arg1 = listPtr, ret 4)
__declspec(noinline) void CallReplicatedListInsert(void* listPtr, uint32_t index, ReplSmartRef* ref) {
    ReplListIter iter{listPtr, index};
    ReplListIter* pIter = &iter;
    uintptr_t fnAddr = kAddr_ReplList_Insert;
    __asm {
        push listPtr
        mov  ecx, ref
        mov  eax, pIter
        call fnAddr
    }
}

struct FO2Event {
    uint32_t id;
    uint32_t category;
    uint32_t playerId;
    uint32_t time;
    uint32_t param;
    uint32_t extra[4];
};
static_assert(sizeof(FO2Event) == 36, "FO2Event must be 36 bytes");

// Calls 0x00457F00 (__usercall: eax = EventManager*, edx = const FO2Event*, stack arg1 = priority, ret 4)
__declspec(noinline) void CallQueueEvent(const FO2Event* ev, uint32_t priority = 0) {
    void* eventMgr = *reinterpret_cast<void**>(kAddr_EventManagerPtr);
    if (!eventMgr || !ev) {
        return;
    }
    uintptr_t fnAddr = kAddr_EventManager_QueueEvent;
    __asm {
        push priority
        mov  edx, ev
        mov  eax, eventMgr
        call fnAddr
    }
}

bool IsHostActive(uint8_t* sess) {
    if (!sess) {
        return false;
    }
    const uint8_t flags = *reinterpret_cast<uint8_t*>(sess + kOff_Session_Flags);
    return (flags & 0x03) == 0x03; // bit 0 = isHost, bit 1 = active
}

uint8_t* GetReplicatedSession(uint8_t* sess) {
    if (!sess) {
        return nullptr;
    }
    return *reinterpret_cast<uint8_t**>(sess + kOff_Session_ReplSessionPtr);
}

int GetSessionPlayersCount(uint8_t* rs) {
    if (!rs) {
        return 0;
    }
    auto* begin = *reinterpret_cast<ReplSmartRef**>(rs + kOff_RS_PlayersVecBegin);
    auto* end = *reinterpret_cast<ReplSmartRef**>(rs + kOff_RS_PlayersVecEnd);
    if (!begin || !end || end < begin) {
        return 0;
    }
    return static_cast<int>(end - begin);
}

void* GetSessionPlayerAt(uint8_t* rs, int idx0) {
    if (!rs || idx0 < 0) {
        return nullptr;
    }
    auto* begin = *reinterpret_cast<ReplSmartRef**>(rs + kOff_RS_PlayersVecBegin);
    auto* end = *reinterpret_cast<ReplSmartRef**>(rs + kOff_RS_PlayersVecEnd);
    if (!begin || !end || begin + idx0 >= end) {
        return nullptr;
    }
    return begin[idx0].ptr;
}

int FindPlayerIndex1Based(uint8_t* rs, void* rp) {
    if (!rs || !rp) {
        return 0;
    }
    auto* begin = *reinterpret_cast<ReplSmartRef**>(rs + kOff_RS_PlayersVecBegin);
    auto* end = *reinterpret_cast<ReplSmartRef**>(rs + kOff_RS_PlayersVecEnd);
    if (!begin || !end || end < begin) {
        return 0;
    }
    const int n = static_cast<int>(end - begin);
    for (int i = 0; i < n; ++i) {
        if (begin[i].ptr == rp) {
            return i + 1;
        }
    }
    return 0;
}

void PruneInvalidBotsLocked(uint8_t* sess) {
    uint8_t* rs = GetReplicatedSession(sess);
    if (!rs) {
        g_bots.clear();
        return;
    }
    g_bots.erase(
        std::remove_if(g_bots.begin(), g_bots.end(),
                       [rs](void* rp) { return FindPlayerIndex1Based(rs, rp) == 0; }),
        g_bots.end());
}

void SetBotStatusLocked(uint8_t* rp, int32_t newStatus) {
    if (!rp) {
        return;
    }
    auto* statusProp = rp + kOff_RP_Status;
    int32_t curStatus = *reinterpret_cast<int32_t*>(statusProp + 0x0C);
    if (curStatus != newStatus) {
        *reinterpret_cast<int32_t*>(statusProp + 0x0C) = newStatus;
        *reinterpret_cast<uint8_t*>(statusProp + 0x04) = 1;
        *reinterpret_cast<uint8_t*>(rp + kOff_RP_Dirty) = 1;
    }
}

void MirrorHostStatusToBots(uint8_t* sess) {
    std::lock_guard<std::mutex> lock(g_botMutex);
    if (g_bots.empty()) {
        return;
    }
    if (!IsHostActive(sess)) {
        g_bots.clear();
        return;
    }
    PruneInvalidBotsLocked(sess);
    if (g_bots.empty()) {
        return;
    }

    auto** localBegin = *reinterpret_cast<uint8_t***>(sess + kOff_Session_LocalPlayersBegin);
    auto** localEnd = *reinterpret_cast<uint8_t***>(sess + kOff_Session_LocalPlayersEnd);
    if (!localBegin || !localEnd || localBegin >= localEnd || !localBegin[0]) {
        return;
    }
    int32_t hostStatus = *reinterpret_cast<int32_t*>(localBegin[0] + kOff_RP_Status + 0x0C);
    // Do not mirror STATUS_CHANGING_CAR (1); keep bots IN_LOBBY (0) while host picks a car.
    int32_t botStatus = (hostStatus == 1) ? 0 : hostStatus;
    for (void* p : g_bots) {
        SetBotStatusLocked(static_cast<uint8_t*>(p), botStatus);
    }
}

// ============================================================================
// Bot Spawn / Delete Core
// ============================================================================

// Returns 1-based player index in Session:GetPlayer(idx), or 0 on failure.
int AddBotInternal() {
    uint8_t* sess = GetSession();
    if (!IsHostActive(sess)) {
        return 0;
    }
    uint8_t* rs = GetReplicatedSession(sess);
    if (!rs) {
        return 0;
    }

    const int curCount = GetSessionPlayersCount(rs);
    const int maxPub = static_cast<int>(*reinterpret_cast<uint32_t*>(rs + kOff_RS_MaxPublicSlots + 0x0C));
    const int maxPriv = static_cast<int>(*reinterpret_cast<uint32_t*>(rs + kOff_RS_MaxPrivateSlots + 0x0C));
    const int maxSlots = std::min(kMaxSlots, std::max(2, maxPub + maxPriv));
    if (curCount >= maxSlots) {
        return 0;
    }

    uint8_t* netMgr = GetNetworkManager();
    if (!netMgr) {
        return 0;
    }
    uint8_t* reg = *reinterpret_cast<uint8_t**>(netMgr + kOff_NetMgr_ReplRegistry);
    if (!reg || *reinterpret_cast<uint8_t*>(reg + kOff_ReplReg_Disabled) != 0) {
        return 0;
    }

    auto createRP = reinterpret_cast<fn_CreateReplicatedPlayer_t>(kAddr_CreateReplicatedPlayer);
    uint8_t* rp = static_cast<uint8_t*>(createRP());
    if (!rp) {
        LogInfo("[BOTS] CreateReplicatedPlayer returned null.");
        return 0;
    }

    void** vtbl = *reinterpret_cast<void***>(rp);

    // Initialize default ReplicatedPlayer fields (vtbl[0x10 / 4] == 0x004FA9D0)
    using fn_initDefaults_t = void(__thiscall*)(void*);
    reinterpret_cast<fn_initDefaults_t>(vtbl[4])(rp);

    // Wire owner callback & temporary reference
    *reinterpret_cast<void**>(rp + kOff_RP_CbUserData) = sess;
    *reinterpret_cast<uintptr_t*>(rp + kOff_RP_CbFunc) = kAddr_ReplPlayer_Callback;
    *reinterpret_cast<uint32_t*>(rp + kOff_RP_RefCount) = 1;

    // Register in replRegistry & broadcast 7-byte create packet to remote clients
    void** beginPtr = *reinterpret_cast<void***>(reg + kOff_ReplReg_ObjectsBegin);
    void** endPtr   = *reinterpret_cast<void***>(reg + kOff_ReplReg_ObjectsEnd);
    void** capPtr   = *reinterpret_cast<void***>(reg + 0x08);
    if (!endPtr || (capPtr && endPtr >= capPtr)) {
        LogInfo("[BOTS] replRegistry full (begin=%p end=%p cap=%p); aborting AddBot.",
                beginPtr, endPtr, capPtr);
        return 0;
    }
    *reinterpret_cast<void**>(rp + kOff_RP_Registry) = reg;
    *reinterpret_cast<void***>(reg + kOff_ReplReg_ObjectsEnd) = endPtr + 1;
    *endPtr = rp;

    uint16_t netId = *reinterpret_cast<uint16_t*>(reg + kOff_ReplReg_NextNetId);
    *reinterpret_cast<uint16_t*>(rp + kOff_RP_NetId) = netId;
    *reinterpret_cast<uint16_t*>(reg + kOff_ReplReg_NextNetId) = static_cast<uint16_t>(netId + 1);

    using fn_getTypeId_t = uint16_t(__thiscall*)(void*);
    const uint16_t typeId = reinterpret_cast<fn_getTypeId_t>(vtbl[2])(rp);
    const uint8_t ownerByte = *reinterpret_cast<uint8_t*>(reg + kOff_ReplReg_OwnerByte);

    uint8_t createPkt[7];
    createPkt[0] = 0x2D;
    createPkt[1] = 0x05;
    createPkt[2] = ownerByte;
    createPkt[3] = static_cast<uint8_t>(netId & 0xFF);
    createPkt[4] = static_cast<uint8_t>((netId >> 8) & 0xFF);
    createPkt[5] = static_cast<uint8_t>(typeId & 0xFF);
    createPkt[6] = static_cast<uint8_t>((typeId >> 8) & 0xFF);

    void* transport = *reinterpret_cast<void**>(netMgr + kOff_NetMgr_Transport);
    if (transport) {
        auto sendRepl = reinterpret_cast<fn_SendReplPacket_t>(kAddr_SendReplPacket);
        sendRepl(transport, createPkt, -1);
    }

    // Set core replicated fields (PeerId = Host localPeerId, unique UId, Primary = 0, Valid = 1, IsLocal = 1)
    const uint32_t hostPeerId = *reinterpret_cast<uint32_t*>(netMgr + kOff_NetMgr_LocalPeerId);
    uint64_t botUid = 0;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        botUid = g_nextBotUid++;
    }

    *reinterpret_cast<uint32_t*>(rp + kOff_RP_PeerId + 0x0C) = hostPeerId;
    *reinterpret_cast<uint8_t*>(rp + kOff_RP_PeerId + 0x04) = 1;

    *reinterpret_cast<uint64_t*>(rp + kOff_RP_UId + 0x10) = botUid;
    *reinterpret_cast<uint8_t*>(rp + kOff_RP_UId + 0x04) = 1;

    *reinterpret_cast<uint8_t*>(rp + kOff_RP_Primary + 0x0C) = 0;
    *reinterpret_cast<uint8_t*>(rp + kOff_RP_Primary + 0x04) = 1;

    *reinterpret_cast<uint8_t*>(rp + kOff_RP_Valid + 0x0C) = 1;
    *reinterpret_cast<uint8_t*>(rp + kOff_RP_Valid + 0x04) = 1;

    *reinterpret_cast<int32_t*>(rp + kOff_RP_Status + 0x0C) = 0; // STATUS_IN_LOBBY
    *reinterpret_cast<uint8_t*>(rp + kOff_RP_Status + 0x04) = 1;

    *reinterpret_cast<uint8_t*>(rp + kOff_RP_Flags) |= 0x02; // IsLocal = true on host
    *reinterpret_cast<uint8_t*>(rp + kOff_RP_Dirty) = 1;

    // Register with VoiceManager (mirrors Session::CreateLocalPlayer so DeletePlayer cleanly unregisters)
    uint8_t* netObj = *reinterpret_cast<uint8_t**>(kAddr_NetworkObjPtr);
    if (netObj) {
        void* voiceMgr = *reinterpret_cast<void**>(netObj + 0x18);
        using fn_regVoice_t = void(__thiscall*)(void*, void*);
        reinterpret_cast<fn_regVoice_t>(vtbl[8])(rp, voiceMgr);
    }

    // Insert into rs->Players ReplicatedList
    ReplSmartRef smartRef{};
    smartRef.ptr = rp;
    smartRef.netId = netId;
    smartRef.flag = 0;
    smartRef.pad = 0;
    smartRef.registry = reg;

    CallReplicatedListInsert(rs + kOff_RS_PlayersList, static_cast<uint32_t>(curCount), &smartRef);

    // Release our temporary ref (rs->Players + repl op queue now hold refs)
    uint32_t& refCount = *reinterpret_cast<uint32_t*>(rp + kOff_RP_RefCount);
    if (refCount > 1) {
        --refCount;
    }

    // Update FilledPublicSlots to reflect total players in rs->Players
    const int newCount = GetSessionPlayersCount(rs);
    *reinterpret_cast<uint32_t*>(rs + kOff_RS_FilledPublicSlots + 0x0C) = static_cast<uint32_t>(newCount & 0x0F);
    *reinterpret_cast<uint8_t*>(rs + kOff_RS_FilledPublicSlots + 0x04) = 1;
    *reinterpret_cast<uint8_t*>(rs + kOff_RS_Dirty) = 1;

    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        g_bots.push_back(rp);
    }

    const int idx1 = FindPlayerIndex1Based(rs, rp);
    const int regObjs = (beginPtr && endPtr >= beginPtr) ? static_cast<int>((endPtr + 1) - beginPtr) : -1;
    LogInfo("[BOTS] Added bot rp=%p netId=%u peerId=%u slot=%d (totalPlayers=%d regObjs=%d)",
            rp, static_cast<unsigned>(netId), hostPeerId, idx1, newCount, regObjs);
    return idx1;
}

bool RemoveBotPtrInternal(uint8_t* sess, void* rp) {
    if (!sess || !rp) {
        return false;
    }
    uint8_t* rs = GetReplicatedSession(sess);
    const bool stillInSession = (rs && FindPlayerIndex1Based(rs, rp) > 0);
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        g_bots.erase(std::remove(g_bots.begin(), g_bots.end(), rp), g_bots.end());
    }
    if (stillInSession) {
        auto delPlayer = reinterpret_cast<fn_Session_DeletePlayerByPtr_t>(kAddr_Session_DeletePlayerByPtr);
        delPlayer(sess, rp);
        LogInfo("[BOTS] Removed bot rp=%p", rp);
        return true;
    }
    return false;
}

bool RemoveLastBotInternal() {
    uint8_t* sess = GetSession();
    void* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        PruneInvalidBotsLocked(sess);
        if (g_bots.empty()) {
            return false;
        }
        target = g_bots.back();
    }
    return RemoveBotPtrInternal(sess, target);
}

bool RemoveBotAtIndex1Based(int idx1) {
    uint8_t* sess = GetSession();
    if (!IsHostActive(sess) || idx1 < 1) {
        return false;
    }
    uint8_t* rs = GetReplicatedSession(sess);
    void* rp = GetSessionPlayerAt(rs, idx1 - 1);
    if (!rp) {
        return false;
    }
    bool isBot = false;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        isBot = std::find(g_bots.begin(), g_bots.end(), rp) != g_bots.end();
    }
    if (!isBot) {
        return false;
    }
    return RemoveBotPtrInternal(sess, rp);
}

void ClearAllBotsInternal(uint8_t* sess) {
    std::vector<void*> toDelete;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        toDelete.swap(g_bots);
    }
    if (!sess || toDelete.empty()) {
        return;
    }
    uint8_t* rs = GetReplicatedSession(sess);
    auto delPlayer = reinterpret_cast<fn_Session_DeletePlayerByPtr_t>(kAddr_Session_DeletePlayerByPtr);
    for (auto it = toDelete.rbegin(); it != toDelete.rend(); ++it) {
        if (rs && FindPlayerIndex1Based(rs, *it) > 0) {
            delPlayer(sess, *it);
        }
    }
    LogInfo("[BOTS] Cleared %u bot(s).", static_cast<unsigned>(toDelete.size()));
}

// ============================================================================
// Lua C API Bridge Functions
// ============================================================================

inline int LuaGetTop(lua_State* L) { return reinterpret_cast<fn_lua_gettop_t>(kAddr_lua_gettop)(L); }
inline int LuaToInteger(lua_State* L, int idx) { return reinterpret_cast<fn_lua_tointeger_t>(kAddr_lua_tointeger)(L, idx); }
inline const char* LuaToString(lua_State* L, int idx) { return reinterpret_cast<fn_lua_tolstring_t>(kAddr_lua_tolstring)(L, idx, nullptr); }
inline void LuaPushNumber(lua_State* L, float v) { reinterpret_cast<fn_lua_pushnumber_t>(kAddr_lua_pushnumber)(L, v); }
inline void LuaPushBool(lua_State* L, bool b) { reinterpret_cast<fn_lua_pushboolean_t>(kAddr_lua_pushboolean)(L, b ? 1 : 0); }

void RegisterLuaFunction(lua_State* L, const char* name, lua_CFunction fn) {
    reinterpret_cast<fn_lua_pushcclosure_t>(kAddr_lua_pushcclosure)(L, fn, 0);
    reinterpret_cast<fn_lua_setfield_t>(kAddr_lua_setfield)(L, kLuaGlobalsIndex, name);
}

int __cdecl Lua_FO2MP_GetDesiredBots(lua_State* L) {
    int val = 0;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        val = g_desiredBots;
    }
    LuaPushNumber(L, static_cast<float>(val));
    return 1;
}

int __cdecl Lua_FO2MP_SetDesiredBots(lua_State* L) {
    int val = 0;
    if (LuaGetTop(L) >= 1) {
        val = LuaToInteger(L, 1);
    }
    val = std::max(0, std::min(kMaxSlots - 1, val));
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        g_desiredBots = val;
    }
    LogInfo("[BOTS] Desired bots set to %d", val);
    return 0;
}

int __cdecl Lua_FO2MP_GetBotCount(lua_State* L) {
    int count = 0;
    uint8_t* sess = GetSession();
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        if (IsHostActive(sess)) {
            PruneInvalidBotsLocked(sess);
            count = static_cast<int>(g_bots.size());
        } else {
            g_bots.clear();
            count = 0;
        }
    }
    LuaPushNumber(L, static_cast<float>(count));
    return 1;
}

int __cdecl Lua_FO2MP_AddBot(lua_State* L) {
    const int idx1 = AddBotInternal();
    LuaPushNumber(L, static_cast<float>(idx1));
    return 1;
}

int __cdecl Lua_FO2MP_RemoveLastBot(lua_State* L) {
    const bool ok = RemoveLastBotInternal();
    LuaPushBool(L, ok);
    return 1;
}

int __cdecl Lua_FO2MP_RemoveBotAtIndex(lua_State* L) {
    int idx1 = (LuaGetTop(L) >= 1) ? LuaToInteger(L, 1) : 0;
    const bool ok = RemoveBotAtIndex1Based(idx1);
    LuaPushBool(L, ok);
    return 1;
}

int __cdecl Lua_FO2MP_ClearAllBots(lua_State* L) {
    ClearAllBotsInternal(GetSession());
    return 0;
}

int __cdecl Lua_FO2MP_IsBotIndex(lua_State* L) {
    int idx1 = (LuaGetTop(L) >= 1) ? LuaToInteger(L, 1) : 0;
    bool isBot = false;
    uint8_t* sess = GetSession();
    if (IsHostActive(sess) && idx1 >= 1) {
        uint8_t* rs = GetReplicatedSession(sess);
        void* rp = GetSessionPlayerAt(rs, idx1 - 1);
        if (rp) {
            std::lock_guard<std::mutex> lock(g_botMutex);
            isBot = std::find(g_bots.begin(), g_bots.end(), rp) != g_bots.end();
        }
    }
    LuaPushBool(L, isBot);
    return 1;
}

int __cdecl Lua_FO2MP_Log(lua_State* L) {
    if (LuaGetTop(L) >= 1) {
        const char* msg = LuaToString(L, 1);
        if (msg) {
            LogInfo("[BOTS-LUA] %s", msg);
        }
    }
    return 0;
}

int __cdecl Lua_FO2MP_GetBotSkill(lua_State* L) {
    LuaPushNumber(L, static_cast<float>(g_desiredBotSkill));
    return 1;
}

int __cdecl Lua_FO2MP_SetBotSkill(lua_State* L) {
    int v = (LuaGetTop(L) >= 1) ? LuaToInteger(L, 1) : 2;
    if (v < 1) v = 1;
    if (v > 4) v = 4;
    if (g_desiredBotSkill != v) {
        g_desiredBotSkill = v;
        LogInfo("[BOTS] AI skill set to %d (1=EASY, 2=NORMAL, 3=HARD, 4=PRO)", v);
    }
    return 0;
}

int __cdecl Lua_FO2MP_IsMultiplayer(lua_State* L) {
    uint8_t* gf = GetGameFlow();
    const bool isMp = (gf && *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) == 6);
    LuaPushBool(L, isMp);
    return 1;
}

int __cdecl Lua_FO2MP_GetOnlineStats(lua_State* L) {
    int rooms = 0;
    int players = 0;
    bool ready = false;
    SteamBridge::Instance().GetMenuOnlineStats(&rooms, &players, &ready);
    LuaPushNumber(L, static_cast<float>(ready ? rooms : -1));
    LuaPushNumber(L, static_cast<float>(players));
    return 2;
}

int __cdecl Lua_FO2MP_GetUpdateVersion(lua_State* L) {
    int maj = 0, min = 0, pat = 0;
    GetAvailableUpdateVersion(&maj, &min, &pat);
    LuaPushNumber(L, static_cast<float>(maj));
    LuaPushNumber(L, static_cast<float>(min));
    LuaPushNumber(L, static_cast<float>(pat));
    return 3;
}

int __cdecl Lua_FO2MP_GetCurrentVersion(lua_State* L) {
    LuaPushNumber(L, static_cast<float>(kModVersionMajor));
    LuaPushNumber(L, static_cast<float>(kModVersionMinor));
    LuaPushNumber(L, static_cast<float>(kModVersionPatch));
    return 3;
}

// Always register FO2MP_* globals on L without caching lua_State* pointers:
// FlatOut 2 destroys and recreates the menu lua_State at the exact same heap address
// when returning from a race/derby to the lobby, so pointer caching leaves FO2MP_* nil!
void RegisterAllLuaFunctions(lua_State* L) {
    if (!L) {
        return;
    }
    RegisterLuaFunction(L, "FO2MP_GetDesiredBots", &Lua_FO2MP_GetDesiredBots);
    RegisterLuaFunction(L, "FO2MP_SetDesiredBots", &Lua_FO2MP_SetDesiredBots);
    RegisterLuaFunction(L, "FO2MP_GetBotSkill", &Lua_FO2MP_GetBotSkill);
    RegisterLuaFunction(L, "FO2MP_SetBotSkill", &Lua_FO2MP_SetBotSkill);
    RegisterLuaFunction(L, "FO2MP_IsMultiplayer", &Lua_FO2MP_IsMultiplayer);
    RegisterLuaFunction(L, "FO2MP_GetOnlineStats", &Lua_FO2MP_GetOnlineStats);
    RegisterLuaFunction(L, "FO2MP_GetUpdateVersion", &Lua_FO2MP_GetUpdateVersion);
    RegisterLuaFunction(L, "FO2MP_GetCurrentVersion", &Lua_FO2MP_GetCurrentVersion);
    RegisterLuaFunction(L, "FO2MP_GetBotCount", &Lua_FO2MP_GetBotCount);
    RegisterLuaFunction(L, "FO2MP_AddBot", &Lua_FO2MP_AddBot);
    RegisterLuaFunction(L, "FO2MP_RemoveLastBot", &Lua_FO2MP_RemoveLastBot);
    RegisterLuaFunction(L, "FO2MP_RemoveBotAtIndex", &Lua_FO2MP_RemoveBotAtIndex);
    RegisterLuaFunction(L, "FO2MP_ClearAllBots", &Lua_FO2MP_ClearAllBots);
    RegisterLuaFunction(L, "FO2MP_IsBotIndex", &Lua_FO2MP_IsBotIndex);
    RegisterLuaFunction(L, "FO2MP_Log", &Lua_FO2MP_Log);
}

// ============================================================================
// In-Memory Lua UI Patching (4:3, 16:10, 16:9, 21:9)
// ============================================================================

std::string ToLowerAscii(const char* s) {
    std::string out;
    if (!s) {
        return out;
    }
    out.reserve(std::strlen(s));
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        out.push_back(static_cast<char>(std::tolower(*p)));
    }
    return out;
}

bool EndsWith(const std::string& str, const char* suffix) {
    const size_t slen = std::strlen(suffix);
    return str.size() >= slen && str.compare(str.size() - slen, slen, suffix) == 0;
}

bool ReplaceFirst(std::string& text, const std::string& from, const std::string& to) {
    const size_t pos = text.find(from);
    if (pos == std::string::npos) {
        return false;
    }
    text.replace(pos, from.size(), to);
    return true;
}

bool PatchLobbyChangeOptions(std::string& src) {
    bool ok = true;

    ok &= ReplaceFirst(
        src,
        "local DerbyDamageLevel=10",
        "local DerbyDamageLevel=10\r\nlocal AIBots=8\r\nlocal AISkill=9");

    ok &= ReplaceFirst(
        src,
        "NumOptions = table.getn(OptionItems)",
        "table.insert(OptionItems, {\r\n"
        "\t\t\tL\"AI BOTS\",\r\n"
        "\t\t\t{L\"0\", L\"1\", L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\"},\r\n"
        "\t\t\t{0, 1, 2, 3, 4, 5, 6, 7},\r\n"
        "\t\t\t1,\r\n"
        "\t\t\ttrue,\r\n"
        "\t\t\tnil,\r\n"
        "\t\t\tL\"Number of AI bot drivers in lobby\"\r\n"
        "\t\t})\r\n"
        "\t\tAIBots = table.getn(OptionItems)\r\n"
        "\t\ttable.insert(OptionItems, {\r\n"
        "\t\t\tL\"AI SKILL\",\r\n"
        "\t\t\t{L\"EASY\", L\"NORMAL\", L\"HARD\", L\"PRO\"},\r\n"
        "\t\t\t{1, 2, 3, 4},\r\n"
        "\t\t\t2,\r\n"
        "\t\t\ttrue,\r\n"
        "\t\t\tnil,\r\n"
        "\t\t\tL\"AI bot driving difficulty\"\r\n"
        "\t\t})\r\n"
        "\t\tAISkill = table.getn(OptionItems)\r\n"
        "\t\tNumOptions = table.getn(OptionItems)");

    ok &= ReplaceFirst(
        src,
        "SetEnabled(Players, false)",
        "SetEnabled(Players, false)\r\n"
        "\tif AIBots and OptionItems[AIBots] then\r\n"
        "\t\tlocal curBots = FO2MP_GetDesiredBots and FO2MP_GetDesiredBots() or 0\r\n"
        "\t\tif curBots < 0 then curBots = 0 elseif curBots > 7 then curBots = 7 end\r\n"
        "\t\tSetSelectedItem(AIBots, curBots + 1)\r\n"
        "\t\tSetEnabled(AIBots, true)\r\n"
        "\tend\r\n"
        "\tif AISkill and OptionItems[AISkill] then\r\n"
        "\t\tlocal curSkill = FO2MP_GetBotSkill and FO2MP_GetBotSkill() or 2\r\n"
        "\t\tif curSkill < 1 then curSkill = 1 elseif curSkill > 4 then curSkill = 4 end\r\n"
        "\t\tSetSelectedItem(AISkill, curSkill)\r\n"
        "\t\tSetEnabled(AISkill, true)\r\n"
        "\tend");

    ok &= ReplaceFirst(
        src,
        "info.DerbyDamageLevel\t= GetSelectedItemValue(DerbyDamageLevel)",
        "info.DerbyDamageLevel\t= GetSelectedItemValue(DerbyDamageLevel)\r\n"
        "\tif AIBots and FO2MP_SetDesiredBots then\r\n"
        "\t\tFO2MP_SetDesiredBots(GetSelectedItemValue(AIBots))\r\n"
        "\tend\r\n"
        "\tif AISkill and FO2MP_SetBotSkill then\r\n"
        "\t\tFO2MP_SetBotSkill(GetSelectedItemValue(AISkill))\r\n"
        "\tend\r\n"
        "\tif FO2MP_SyncBotsInLobby then\r\n"
        "\t\tFO2MP_SyncBotsInLobby(true)\r\n"
        "\tend");

    return ok;
}

bool PatchMultiplayerCreateGame(std::string& src) {
    bool ok = true;

    ok &= ReplaceFirst(
        src,
        "local DerbyDamageLevel=10",
        "local DerbyDamageLevel=10\r\nlocal AIBots=8\r\nlocal AISkill=9");

    ok &= ReplaceFirst(
        src,
        "NumOptions = table.getn(OptionItems)",
        "table.insert(OptionItems, {\r\n"
        "\t\t\tL\"AI BOTS\",\r\n"
        "\t\t\t{L\"0\", L\"1\", L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\"},\r\n"
        "\t\t\t{0, 1, 2, 3, 4, 5, 6, 7},\r\n"
        "\t\t\t1,\r\n"
        "\t\t\ttrue,\r\n"
        "\t\t\tnil,\r\n"
        "\t\t\tL\"Number of AI bot drivers in lobby\"\r\n"
        "\t\t})\r\n"
        "\t\tAIBots = table.getn(OptionItems)\r\n"
        "\t\ttable.insert(OptionItems, {\r\n"
        "\t\t\tL\"AI SKILL\",\r\n"
        "\t\t\t{L\"EASY\", L\"NORMAL\", L\"HARD\", L\"PRO\"},\r\n"
        "\t\t\t{1, 2, 3, 4},\r\n"
        "\t\t\t2,\r\n"
        "\t\t\ttrue,\r\n"
        "\t\t\tnil,\r\n"
        "\t\t\tL\"AI bot driving difficulty\"\r\n"
        "\t\t})\r\n"
        "\t\tAISkill = table.getn(OptionItems)\r\n"
        "\t\tNumOptions = table.getn(OptionItems)");

    ok &= ReplaceFirst(
        src,
        "Creating=false",
        "Creating=false\r\n"
        "\tif AIBots and OptionItems[AIBots] then\r\n"
        "\t\tlocal curBots = FO2MP_GetDesiredBots and FO2MP_GetDesiredBots() or 0\r\n"
        "\t\tif curBots < 0 then curBots = 0 elseif curBots > 7 then curBots = 7 end\r\n"
        "\t\tSetSelectedItem(AIBots, curBots + 1)\r\n"
        "\t\tSetEnabled(AIBots, true)\r\n"
        "\tend\r\n"
        "\tif AISkill and OptionItems[AISkill] then\r\n"
        "\t\tlocal curSkill = FO2MP_GetBotSkill and FO2MP_GetBotSkill() or 2\r\n"
        "\t\tif curSkill < 1 then curSkill = 1 elseif curSkill > 4 then curSkill = 4 end\r\n"
        "\t\tSetSelectedItem(AISkill, curSkill)\r\n"
        "\t\tSetEnabled(AISkill, true)\r\n"
        "\tend");

    ok &= ReplaceFirst(
        src,
        "info.DerbyDamageLevel\t= GetSelectedItemValue(DerbyDamageLevel)",
        "info.DerbyDamageLevel\t= GetSelectedItemValue(DerbyDamageLevel)\r\n"
        "\tif AIBots and FO2MP_SetDesiredBots then\r\n"
        "\t\tFO2MP_SetDesiredBots(GetSelectedItemValue(AIBots))\r\n"
        "\tend\r\n"
        "\tif AISkill and FO2MP_SetBotSkill then\r\n"
        "\t\tFO2MP_SetBotSkill(GetSelectedItemValue(AISkill))\r\n"
        "\tend");

    return ok;
}

bool PatchMainMenuOnlineCounter(std::string& src) {
    bool ok = true;

    ok &= ReplaceFirst(
        src,
        "function menu_mainmenu.init(self)\r\n\tself.parent:init(self)",
        "function menu_mainmenu.init(self)\r\n\tself.parent:init(self)\r\n"
        "\tself._fo2mp_status_text = nil\r\n"
        "\tself._fo2mp_next_check = 0\r\n"
        "\tself._fo2mp_status_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_online_status\",\r\n"
        "\t\tTitle=ConvertToWString(\"ROOMS: ...\"),\r\n"
        "\t\tPosition=SAFEPOS(16, 72),\r\n"
        "\t\tSize=SIZE(320, 28),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontmedium(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}\r\n"
        "\tself._fo2mp_update_text = \"\"\r\n"
        "\tself._fo2mp_update_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_update_status\",\r\n"
        "\t\tTitle=L\"\",\r\n"
        "\t\tPosition=SAFEPOS(16, 94),\r\n"
        "\t\tSize=SIZE(360, 24),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontsmall(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}");

    ok &= ReplaceFirst(
        src,
        "function menu_mainmenu.update(self,time)\r\n\tself.parent:update(self,time)",
        "function menu_mainmenu.update(self,time)\r\n\tself.parent:update(self,time)\r\n"
        "\tif self._fo2mp_status_win and FO2MP_GetOnlineStats and (not self._fo2mp_next_check or time >= self._fo2mp_next_check) then\r\n"
        "\t\tself._fo2mp_next_check = time + 0.5\r\n"
        "\t\tlocal rooms, players = FO2MP_GetOnlineStats()\r\n"
        "\t\tlocal txt = \"ROOMS: ...\"\r\n"
        "\t\tif rooms and rooms >= 0 then\r\n"
        "\t\t\tif rooms > 0 then\r\n"
        "\t\t\t\ttxt = string.format(\"ROOMS: %d (%d)\", rooms, players or 0)\r\n"
        "\t\t\telse\r\n"
        "\t\t\t\ttxt = \"ROOMS: 0\"\r\n"
        "\t\t\tend\r\n"
        "\t\tend\r\n"
        "\t\tif txt ~= self._fo2mp_status_text then\r\n"
        "\t\t\tself._fo2mp_status_text = txt\r\n"
        "\t\t\tself._fo2mp_status_win:SetTitle(ConvertToWString(txt))\r\n"
        "\t\tend\r\n"
        "\t\tif self._fo2mp_update_win and FO2MP_GetCurrentVersion then\r\n"
        "\t\t\tlocal cmaj, cmin, cpat = FO2MP_GetCurrentVersion()\r\n"
        "\t\t\tlocal utxt = string.format(\"FO2MP v%d.%d.%d\", cmaj or 1, cmin or 0, cpat or 0)\r\n"
        "\t\t\tif FO2MP_GetUpdateVersion then\r\n"
        "\t\t\t\tlocal maj, min, pat = FO2MP_GetUpdateVersion()\r\n"
        "\t\t\t\tif maj and maj > 0 then\r\n"
        "\t\t\t\t\tutxt = string.format(\"%s (UPDATE: v%d.%d.%d)\", utxt, maj, min or 0, pat or 0)\r\n"
        "\t\t\t\tend\r\n"
        "\t\t\tend\r\n"
        "\t\t\tif utxt ~= self._fo2mp_update_text then\r\n"
        "\t\t\t\tself._fo2mp_update_text = utxt\r\n"
        "\t\t\t\tself._fo2mp_update_win:SetTitle(ConvertToWString(utxt))\r\n"
        "\t\t\tend\r\n"
        "\t\tend\r\n"
        "\tend");

    ok &= ReplaceFirst(
        src,
        "function menu_mainmenu.deinit(self)\r\n\tself.parent:deinit(self)",
        "function menu_mainmenu.deinit(self)\r\n\tself._fo2mp_status_win = nil\r\n\tself._fo2mp_status_text = nil\r\n\tself._fo2mp_update_win = nil\r\n\tself._fo2mp_update_text = nil\r\n\tself.parent:deinit(self)");

    return ok;
}

bool PatchMultiplayerMenuOnlineCounter(std::string& src) {
    bool ok = true;

    ok &= ReplaceFirst(
        src,
        "function menu_multiplayer.init(self) \r\n\tself.parent:init(self)",
        "function menu_multiplayer.init(self)\r\n\tself.parent:init(self)\r\n"
        "\tself._fo2mp_status_text = nil\r\n"
        "\tself._fo2mp_next_check = 0\r\n"
        "\tself._fo2mp_status_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_online_status\",\r\n"
        "\t\tTitle=ConvertToWString(\"ROOMS: ...\"),\r\n"
        "\t\tPosition=SAFEPOS(16, 72),\r\n"
        "\t\tSize=SIZE(320, 28),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontmedium(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}\r\n"
        "\tself._fo2mp_update_text = \"\"\r\n"
        "\tself._fo2mp_update_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_update_status\",\r\n"
        "\t\tTitle=L\"\",\r\n"
        "\t\tPosition=SAFEPOS(16, 94),\r\n"
        "\t\tSize=SIZE(360, 24),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontsmall(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}");

    if (!ok) {
        ok = ReplaceFirst(
            src,
            "function menu_multiplayer.init(self)\r\n\tself.parent:init(self)",
            "function menu_multiplayer.init(self)\r\n\tself.parent:init(self)\r\n"
            "\tself._fo2mp_status_text = nil\r\n"
            "\tself._fo2mp_next_check = 0\r\n"
            "\tself._fo2mp_status_win = StaticText{\r\n"
            "\t\tName=\"fo2mp_online_status\",\r\n"
            "\t\tTitle=ConvertToWString(\"ROOMS: ...\"),\r\n"
            "\t\tPosition=SAFEPOS(16, 72),\r\n"
            "\t\tSize=SIZE(320, 28),\r\n"
            "\t\tLayer=6,\r\n"
            "\t\tFont=fontmedium(),\r\n"
            "\t\tColor=GetPaletteColor(34)\r\n"
            "\t}");
    }

    ok &= ReplaceFirst(
        src,
        "function menu_multiplayer.deinit(self)",
        "function menu_multiplayer.update(self,time)\r\n"
        "\tself.parent:update(self,time)\r\n"
        "\tif self._fo2mp_status_win and FO2MP_GetOnlineStats and (not self._fo2mp_next_check or time >= self._fo2mp_next_check) then\r\n"
        "\t\tself._fo2mp_next_check = time + 0.5\r\n"
        "\t\tlocal rooms, players = FO2MP_GetOnlineStats()\r\n"
        "\t\tlocal txt = \"ROOMS: ...\"\r\n"
        "\t\tif rooms and rooms >= 0 then\r\n"
        "\t\t\tif rooms > 0 then\r\n"
        "\t\t\t\ttxt = string.format(\"ROOMS: %d (%d)\", rooms, players or 0)\r\n"
        "\t\t\telse\r\n"
        "\t\t\t\ttxt = \"ROOMS: 0\"\r\n"
        "\t\t\tend\r\n"
        "\t\tend\r\n"
        "\t\tif txt ~= self._fo2mp_status_text then\r\n"
        "\t\t\tself._fo2mp_status_text = txt\r\n"
        "\t\t\tself._fo2mp_status_win:SetTitle(ConvertToWString(txt))\r\n"
        "\t\tend\r\n"
        "\tend\r\n"
        "end\r\n\r\n"
        "function menu_multiplayer.deinit(self)\r\n"
        "\tself._fo2mp_status_win = nil\r\n"
        "\tself._fo2mp_status_text = nil\r\n"
        "\tself._fo2mp_update_win = nil\r\n"
        "\tself._fo2mp_update_text = nil");

    return ok;
}

bool PatchHandicapBed(std::string& src) {
    // Runs in a data-loader lua_State (may not have math/table stdlibs), so use pure Lua 5.0 only.
    src.append(
        "\r\n-- FO2MP: apply chosen multiplayer AI skill to Levels[1]\r\n"
        "if FO2MP_IsMultiplayer and FO2MP_IsMultiplayer() and Levels and Levels[1] then\r\n"
        "\tlocal n = 0\r\n"
        "\twhile Levels[n + 1] ~= nil do n = n + 1 end\r\n"
        "\tlocal sk = FO2MP_GetBotSkill and FO2MP_GetBotSkill() or 2\r\n"
        "\tlocal srcIdx = 1\r\n"
        "\tif sk == 2 then\r\n"
        "\t\twhile srcIdx * 2 < n do srcIdx = srcIdx + 1 end\r\n"
        "\telseif sk >= 3 then\r\n"
        "\t\tsrcIdx = n\r\n"
        "\tend\r\n"
        "\tlocal dst = Levels[srcIdx]\r\n"
        "\tif dst then\r\n"
        "\t\tif sk == 1 then\r\n"
        "\t\t\tif dst.HandicapProfileSpeedLimit then dst.HandicapProfileSpeedLimit = dst.HandicapProfileSpeedLimit * 0.85 end\r\n"
        "\t\t\tif dst.CatchUpProfileRange then dst.CatchUpProfileRange = dst.CatchUpProfileRange * 0.60 end\r\n"
        "\t\t\tif dst.HandicapProfileRange then dst.HandicapProfileRange = dst.HandicapProfileRange * 1.40 end\r\n"
        "\t\telseif sk == 3 then\r\n"
        "\t\t\tif dst.HandicapProfileSpeedLimit and dst.HandicapProfileSpeedLimit < 0.98 then dst.HandicapProfileSpeedLimit = 0.98 end\r\n"
        "\t\t\tif dst.HandicapProfileRange then dst.HandicapProfileRange = dst.HandicapProfileRange * 0.45 end\r\n"
        "\t\t\tif dst.CatchUpProfileRange then dst.CatchUpProfileRange = dst.CatchUpProfileRange * 1.25 end\r\n"
        "\t\telseif sk == 4 then\r\n"
        "\t\t\tif dst.HandicapProfileSpeedLimit then dst.HandicapProfileSpeedLimit = 1.0 end\r\n"
        "\t\t\tif dst.HandicapProfileRange then dst.HandicapProfileRange = 0.0 end\r\n"
        "\t\t\tif dst.CatchUpProfileRange then dst.CatchUpProfileRange = dst.CatchUpProfileRange * 1.50 end\r\n"
        "\t\tend\r\n"
        "\t\tLevels[1] = dst\r\n"
        "\tend\r\n"
        "end\r\n");
    return true;
}

static const char* kLuaBotSyncSnippet = R"FO2LUA(
local FO2MP_BotRoster = {
	{ name = L"Jack [BOT]",  gender = 0 },
	{ name = L"Sofia [BOT]", gender = 1 },
	{ name = L"Frank [BOT]", gender = 0 },
	{ name = L"Katie [BOT]", gender = 1 },
	{ name = L"Jason [BOT]", gender = 0 },
	{ name = L"Sally [BOT]", gender = 1 },
	{ name = L"Ray [BOT]",   gender = 0 },
}

local FO2MP_LastBotSig = nil

local function FO2MP_BuildBotCarPool(info, hostCar, nextEventType)
	if info.CarClass >= 5 then
		local c = info.CarClass - 5
		if c < 0 then c = 0 end
		return { { index = c } }
	end
	if info.CarClass >= 1 and info.CarClass <= 4 then
		local list = CarlistFromClass(info.CarClass, false, true)
		if list and table.getn(list) > 0 then
			return list
		end
	end
	if info.CarClass == -1 and hostCar ~= nil and hostCar >= 0 then
		return { { index = hostCar } }
	end
	-- Any Car: prefer the class that matches the host's car (or Derby/ClassA fallback)
	if hostCar ~= nil then
		for cls = 1, 3 do
			local list = CarlistFromClass(cls, false, true)
			if list then
				for _, entry in ipairs(list) do
					if entry.index == hostCar then
						return list
					end
				end
			end
		end
	end
	local fallback = CarlistFromClass(SessionInfo.CarClass.ClassA, false, true)
	if fallback and table.getn(fallback) > 0 then
		return fallback
	end
	return { { index = 0 } }
end

function FO2MP_SyncBotsInLobby(forceRefresh)
	if not Session or not Session:IsHost() then
		return
	end
	if not FO2MP_GetDesiredBots then
		return
	end

	local info = Session:GetInfo()
	if not info then
		return
	end

	local nextEventType = ReplicatedSession.GAMETYPE_RACE
	if info.Races and info.NextRace and info.Races[info.NextRace] then
		nextEventType = info.Races[info.NextRace].EventType
	end

	local desired = FO2MP_GetDesiredBots()
	if nextEventType == ReplicatedSession.GAMETYPE_STUNT then
		desired = 0
	end

	local totalPlayers = Session:GetNumPlayers()
	local curBots = FO2MP_GetBotCount()
	local humanCount = totalPlayers - curBots
	if humanCount < 1 then humanCount = 1 end

	local maxSlots = info.MaxPublicSlots + info.MaxPrivateSlots
	if maxSlots > 8 then maxSlots = 8 end
	if maxSlots < 2 then maxSlots = 2 end

	local maxBotsAllowed = maxSlots - humanCount
	if maxBotsAllowed < 0 then maxBotsAllowed = 0 end

	local targetBots = desired
	if targetBots > maxBotsAllowed then
		targetBots = maxBotsAllowed
	end

	local changedCount = false
	while curBots < targetBots do
		local idx = FO2MP_AddBot()
		if idx == nil or idx <= 0 then
			break
		end
		curBots = curBots + 1
		changedCount = true
	end
	while curBots > targetBots do
		if not FO2MP_RemoveLastBot() then
			break
		end
		curBots = curBots - 1
		changedCount = true
	end

	if curBots <= 0 then
		FO2MP_LastBotSig = nil
		return
	end

	local hostPlayer = Session:GetLocalPlayer(1)
	local hostCar = hostPlayer and hostPlayer.Car or 0
	local hostCarValid = hostPlayer and hostPlayer.CarValid and 1 or 0
	local sig = string.format("%d:%d:%d:%d:%d:%d", curBots, info.CarClass, info.CarUpgrades, info.NextRace, hostCar, hostCarValid)

	local needApply = forceRefresh or changedCount or (sig ~= FO2MP_LastBotSig)
	totalPlayers = Session:GetNumPlayers()
	if not needApply then
		for i = 1, totalPlayers do
			if FO2MP_IsBotIndex(i) then
				local p = Session:GetPlayer(i)
				if p and (not p:IsReady() or not p.CarValid or not p.Valid) then
					needApply = true
					break
				end
			end
		end
	end

	if not needApply then
		return
	end
	FO2MP_LastBotSig = sig

	local carPool = FO2MP_BuildBotCarPool(info, hostCar, nextEventType)
	local poolSize = table.getn(carPool)
	if poolSize < 1 then
		carPool = { { index = 0 } }
		poolSize = 1
	end

	local botUpgrade = info.CarUpgrades
	if botUpgrade == SessionInfo.CarUpgrades.Any then
		botUpgrade = SessionInfo.CarUpgrades.All
	end

	local botOrd = 0
	for i = 1, totalPlayers do
		if FO2MP_IsBotIndex(i) then
			botOrd = botOrd + 1
			local p = Session:GetPlayer(i)
			if p then
				local profile = FO2MP_BotRoster[math.mod(botOrd - 1, table.getn(FO2MP_BotRoster)) + 1]
				local chosenCar = carPool[math.mod(botOrd - 1, poolSize) + 1].index
				if poolSize > 1 and chosenCar == hostCar and info.CarClass < 5 then
					chosenCar = carPool[math.mod(botOrd, poolSize) + 1].index
				end
				p.Name = profile.name
				p.CharacterType = profile.gender
				p.Car = chosenCar
				p.CarSkin = 1
				p.UpgradeLevel = botUpgrade
				p.CarValid = true
				if not p:IsReady() then
					p:SetReady(true)
				end
			end
		end
	end
end
)FO2LUA";

bool PatchMultiplayerLobby(std::string& src) {
    bool ok = true;

    // 1. Define FO2MP_SyncBotsInLobby right before EnterLobby
    ok &= ReplaceFirst(
        src,
        "function EnterLobby(backmenu)",
        std::string(kLuaBotSyncSnippet) + "\r\nfunction EnterLobby(backmenu)");

    // 2. Host clicking Kick on a bot removes the bot immediately instead of starting a kick vote
    ok &= ReplaceFirst(
        src,
        "local function StartKickVote(playerNum)",
        "local function StartKickVote(playerNum)\r\n"
        "\tif Session:IsHost() and FO2MP_IsBotIndex and FO2MP_IsBotIndex(playerNum) then\r\n"
        "\t\tif FO2MP_RemoveBotAtIndex(playerNum) then\r\n"
        "\t\t\tlocal d = FO2MP_GetDesiredBots()\r\n"
        "\t\t\tif d > 0 then FO2MP_SetDesiredBots(d - 1) end\r\n"
        "\t\tend\r\n"
        "\t\tMode = LOBBY\r\n"
        "\t\tBuildLobbyMenuButtons()\r\n"
        "\t\treturn\r\n"
        "\tend");

    // 2b. In Player Details, bots only show Kick (avoids GameSpy players list lookup on bot UId)
    ok &= ReplaceFirst(
        src,
        "SelectedPlayerValid = true",
        "SelectedPlayerValid = true\r\n"
        "\tif Session:IsHost() and FO2MP_IsBotIndex and FO2MP_IsBotIndex(playerNum) then\r\n"
        "\t\ttable.insert(menu_multiplayer_lobby.items, { ICON_MULTIPLAYER_PLAYER_KICK, function() StartKickVote(playerNum) end, ICON(menu_multiplayer_lobby, \"icon_kick_player\") } )\r\n"
        "\t\tGUI:InitMenuButtons(menu_multiplayer_lobby.items)\r\n"
        "\t\tGUI:ShowMenuButtons()\r\n"
        "\t\tActivePlayerOption = 1\r\n"
        "\t\tGUI:SetActiveItem(ActivePlayerOption)\r\n"
        "\t\treturn\r\n"
        "\tend");

    // 3. On Host, Primary local player stays PLAYERTYPE_LOCAL while non-Primary local players (bots) become PLAYERTYPE_AI
    ok &= ReplaceFirst(
        src,
        "table.Type=PLAYERTYPE_LOCAL",
        "if player.Primary then table.Type=PLAYERTYPE_LOCAL else table.Type=PLAYERTYPE_AI end");

    // 4. Clean up all bots cleanly before deleting session on lobby exit
    ok &= ReplaceFirst(
        src,
        "Session:DeleteSession()",
        "if FO2MP_ClearAllBots then FO2MP_ClearAllBots() end\r\n\t\t\tSession:DeleteSession()");

    // 5. Keep bots synchronized in lobby update (handles initial entry, car/option/track changes, and returning after race)
    ok &= ReplaceFirst(
        src,
        "local sessionchanged = Session:HasSessionChanged()",
        "if FO2MP_SyncBotsInLobby then FO2MP_SyncBotsInLobby(false) end\r\n\tlocal sessionchanged = Session:HasSessionChanged()");

    return ok;
}

struct MemReaderCtx {
    const char* data;
    size_t size;
    bool done;
};

const char* __cdecl MemLuaReader(lua_State*, void* ud, size_t* sz) {
    auto* ctx = static_cast<MemReaderCtx*>(ud);
    if (!ctx || ctx->done || !ctx->data || ctx->size == 0) {
        *sz = 0;
        return nullptr;
    }
    ctx->done = true;
    *sz = ctx->size;
    return ctx->data;
}

int __cdecl Hook_lua_load(lua_State* L, lua_Reader reader, void* data, const char* chunkname) {
    RegisterAllLuaFunctions(L);

    if (chunkname && reader) {
        const std::string lower = ToLowerAscii(chunkname);
        const bool isChangeOpts = EndsWith(lower, "lobbychangeoptions.bed");
        const bool isCreateGame = EndsWith(lower, "multiplayercreategame.bed");
        const bool isLobby = EndsWith(lower, "multiplayerlobby.bed");
        const bool isHandicap = EndsWith(lower, "handicap.bed");
        const bool isMainMenu = EndsWith(lower, "mainmenu.bed");
        const bool isMpMenu = EndsWith(lower, "multiplayermenu.bed");

        if (isChangeOpts || isCreateGame || isLobby || isHandicap || isMainMenu || isMpMenu) {
            std::string src;
            for (;;) {
                size_t chunkSize = 0;
                const char* chunk = reader(L, data, &chunkSize);
                if (!chunk || chunkSize == 0) {
                    break;
                }
                src.append(chunk, chunkSize);
            }

            bool patched = false;
            if (isChangeOpts) {
                patched = PatchLobbyChangeOptions(src);
            } else if (isCreateGame) {
                patched = PatchMultiplayerCreateGame(src);
            } else if (isLobby) {
                patched = PatchMultiplayerLobby(src);
            } else if (isHandicap) {
                patched = PatchHandicapBed(src);
                LogInfo("[BOTS] Patched handicap.bed for MP (skill=%d, bytes=%u)",
                        g_desiredBotSkill, static_cast<unsigned>(src.size()));
            } else if (isMainMenu) {
                patched = PatchMainMenuOnlineCounter(src);
            } else if (isMpMenu) {
                patched = PatchMultiplayerMenuOnlineCounter(src);
            }

            LogInfo("[BOTS] lua_load '%s' (state=%p): bytes=%u patched=%d",
                    chunkname, L, static_cast<unsigned>(src.size()), patched ? 1 : 0);

            MemReaderCtx ctx{src.data(), src.size(), false};
            return g_orig_lua_load(L, &MemLuaReader, &ctx, chunkname);
        }
    }

    return g_orig_lua_load(L, reader, data, chunkname);
}

// ============================================================================
// GameFlow & NetworkPlayerHost Hooks (AI Car/Upgrades + Network Replication)
// ============================================================================

struct SavedPlayerInfo {
    int32_t car;
    int32_t carSkin;
    int32_t carUpgrades;
    int32_t type;
    int32_t charType;
    uint32_t peerId;
    uint32_t networkId;
    uint32_t primary;
};

void __stdcall Hook_GameFlow_CreatePlayers(void* gfPtr) {
    g_allHumansDoneTimeMs = -1;
    g_forcedBotDnfSent = false;

    auto* gf = static_cast<uint8_t*>(gfPtr);
    const int32_t mode = gf ? *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) : 0;

    SavedPlayerInfo saved[kMaxSlots]{};
    bool hasMultiplayerAI = false;

    if (gf && mode == 6) {
        int aiCount = 0;
        for (int i = 0; i < kMaxSlots; ++i) {
            uint8_t* pi = gf + kOff_GameFlow_PlayerInfo + i * kStride_PlayerInfo;
            saved[i].car         = *reinterpret_cast<int32_t*>(pi + 0x20);
            saved[i].carSkin     = *reinterpret_cast<int32_t*>(pi + 0x24);
            saved[i].carUpgrades = *reinterpret_cast<int32_t*>(pi + 0x28);
            saved[i].type        = *reinterpret_cast<int32_t*>(pi + 0x2C);
            saved[i].charType    = *reinterpret_cast<int32_t*>(pi + 0x34);
            saved[i].peerId      = *reinterpret_cast<uint32_t*>(pi + 0x38);
            saved[i].networkId   = *reinterpret_cast<uint32_t*>(pi + 0x3C);
            saved[i].primary     = *reinterpret_cast<uint32_t*>(pi + 0x40);
            if (saved[i].type == 4) {
                hasMultiplayerAI = true;
                ++aiCount;
            }
        }
        LogInfo("[BOTS] CreatePlayers pre-call: mode=%d rules=%d aiCount=%d",
                mode, *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_GameRules), aiCount);
    }

    SetMultiplayerBotSkinPatch(mode == 6 && hasMultiplayerAI);

    g_orig_GameFlow_CreatePlayers(gfPtr);

    if (!gf || !hasMultiplayerAI) {
        return;
    }

    uint8_t* playerHost = *reinterpret_cast<uint8_t**>(gf + kOff_GameFlow_PlayerHost);
    if (!playerHost) {
        return;
    }

    auto** allBegin = *reinterpret_cast<uint8_t***>(playerHost + kOff_PlayerHost_AllBegin);
    auto** allEnd = *reinterpret_cast<uint8_t***>(playerHost + kOff_PlayerHost_AllEnd);
    if (!allBegin || !allEnd || allEnd < allBegin) {
        return;
    }

    auto applyUpgrades = reinterpret_cast<fn_ApplyCarUpgrades_t>(kAddr_ApplyCarUpgrades);
    const int32_t gameRules = *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_GameRules);

    for (auto** it = allBegin; it < allEnd; ++it) {
        uint8_t* player = *it;
        if (!player) {
            continue;
        }
        const int32_t pType = *reinterpret_cast<int32_t*>(player + kOff_Player_Type);
        if (pType != 4) { // PLAYERTYPE_AI
            continue;
        }
        const int32_t slot = *reinterpret_cast<int32_t*>(player + kOff_Player_PlayerId) - 1;
        if (slot < 0 || slot >= kMaxSlots || saved[slot].type != 4) {
            continue;
        }

        // Restore PlayerInfo[slot].Car/CarSkin (AIPlayer::ctor overwrites them from singleplayer AI profile)
        uint8_t* pi = gf + kOff_GameFlow_PlayerInfo + slot * kStride_PlayerInfo;
        *reinterpret_cast<int32_t*>(pi + 0x20) = saved[slot].car;
        *reinterpret_cast<int32_t*>(pi + 0x24) = saved[slot].carSkin;

        const int32_t carSkin = (gameRules == 2) ? 1 : saved[slot].carSkin;
        *reinterpret_cast<int32_t*>(player + kOff_Player_Car)       = saved[slot].car;
        *reinterpret_cast<int32_t*>(player + kOff_Player_CarSkin)   = carSkin;
        *reinterpret_cast<int32_t*>(player + kOff_Player_CharType)  = saved[slot].charType;
        *reinterpret_cast<int32_t*>(player + kOff_Player_CharSkin)  = 1;
        *reinterpret_cast<uint32_t*>(player + kOff_Player_NetworkId)= saved[slot].networkId;

        // Recompute car upgrades array for the overridden car
        float upgradeFrac = 0.0f;
        if (saved[slot].carUpgrades == 2) {
            upgradeFrac = 0.5f;
        } else if (saved[slot].carUpgrades >= 3) {
            upgradeFrac = 1.0f;
        }
        std::memset(player + kOff_Player_Upgrades, 0, 19 * sizeof(float));
        applyUpgrades(gf + kOff_GameFlow_CarUpgradesTable, saved[slot].car, upgradeFrac, player + kOff_Player_Upgrades);

        LogInfo("[BOTS] Configured AIPlayer slot=%d car=%d skin=%d char=%d upg=%.1f netId=%u",
                slot, saved[slot].car, carSkin, saved[slot].charType, upgradeFrac, saved[slot].networkId);
    }
}

// Temporarily exposes AIPlayers alongside human LocalPlayers inside NetworkPlayerHost::localPlayers
// without mutating engine-owned heap vectors.
class ScopedLocalPlayersSwap {
public:
    explicit ScopedLocalPlayersSwap(void* playerHostPtr) : host_(static_cast<uint8_t*>(playerHostPtr)) {
        if (!host_) {
            return;
        }
        uint8_t* gf = GetGameFlow();
        if (!gf || *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) != 6) {
            return;
        }

        auto** allBegin = *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_AllBegin);
        auto** allEnd   = *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_AllEnd);
        if (!allBegin || !allEnd || allEnd <= allBegin) {
            return;
        }

        auto** locBegin = *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalBegin);
        auto** locEnd   = *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalEnd);
        auto** locCap   = *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalCap);

        int count = 0;
        if (locBegin && locEnd && locEnd > locBegin) {
            for (auto** it = locBegin; it < locEnd && count < kMaxSlots; ++it) {
                temp_[count++] = *it;
            }
        }

        bool addedAI = false;
        for (auto** it = allBegin; it < allEnd && count < kMaxSlots; ++it) {
            uint8_t* p = *it;
            if (!p || *reinterpret_cast<int32_t*>(p + kOff_Player_Type) != 4) {
                continue;
            }
            bool dup = false;
            for (int k = 0; k < count; ++k) {
                if (temp_[k] == p) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                temp_[count++] = p;
                addedAI = true;
            }
        }

        if (!addedAI) {
            return;
        }

        origBegin_ = locBegin;
        origEnd_   = locEnd;
        origCap_   = locCap;
        swapped_   = true;

        *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalBegin) = temp_;
        *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalEnd)   = temp_ + count;
        *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalCap)   = temp_ + kMaxSlots;
    }

    ~ScopedLocalPlayersSwap() {
        if (swapped_ && host_) {
            *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalBegin) = origBegin_;
            *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalEnd)   = origEnd_;
            *reinterpret_cast<uint8_t***>(host_ + kOff_PlayerHost_LocalCap)   = origCap_;
        }
    }

private:
    uint8_t* host_ = nullptr;
    uint8_t** origBegin_ = nullptr;
    uint8_t** origEnd_ = nullptr;
    uint8_t** origCap_ = nullptr;
    uint8_t* temp_[kMaxSlots]{};
    bool swapped_ = false;
};

void __fastcall Hook_NetPlayerHost_OnStart(void* self, void* edx, int arg) {
    ScopedLocalPlayersSwap swap(self);
    g_orig_NetPlayerHost_OnStart(self, edx, arg);
}

void __fastcall Hook_NetPlayerHost_Shutdown(void* self, void* edx) {
    ScopedLocalPlayersSwap swap(self);
    g_orig_NetPlayerHost_Shutdown(self, edx);
}

void __stdcall Hook_NetPlayerHost_UpdateNet(void* self) {
    ScopedLocalPlayersSwap swap(self);
    g_orig_NetPlayerHost_UpdateNet(self);
}

// ============================================================================
// RaceScoreManager Hooks (Fix MP Wreck Softlock + AI Finish Grace Timer)
// ============================================================================

// Vanilla FlatOut 2 bug in RaceScoreManager::OnEvent (0x0047D4A0):
// In Multiplayer (Mode == 6), ScoreManager only listens on NetworkEventManager, not local EventManager.
// When a player wrecks (0x178C), RacePlayerScore::OnEvent sets isDNF=1 and calls DispatchImmediate(0x178E)
// on the local EventManager (which never reaches RaceScoreManager), while RaceScoreManager::OnEvent's
// jump table maps 0x178C to a NO-OP without setting dirtyFlag (+0x28). Because isDNF is already 1,
// RacePlayerScore::Update also skips the 60s countdown forever, so if the last unfinished car wrecks,
// RaceScoreManager::Update sees dirtyFlag==0 forever and never calls EndRace().
void __fastcall Hook_RaceScoreManager_OnEvent(void* self, void* edx, const void* evPtr) {
    g_orig_RaceScoreManager_OnEvent(self, edx, evPtr);

    if (!self || !evPtr) {
        return;
    }
    const auto* ev = static_cast<const uint32_t*>(evPtr);
    const uint32_t evId = ev[0];
    const uint32_t evCat = ev[1];
    const uint32_t evPlayerId = ev[2];
    const uint32_t evTime = ev[3];

    if (evCat == 0x20 && (evId == 0x178B || evId == 0x178C || evId == 0x178E)) {
        const char* tag = (evId == 0x178B) ? "FINISHED" : (evId == 0x178C ? "WRECKED" : "DNF");
        LogInfo("[BOTS] RaceScore event 0x%X (%s) player=%u time=%u", evId, tag, evPlayerId, evTime);

        if (evId == 0x178C) {
            uint8_t* gf = GetGameFlow();
            if (gf && *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) == 6) {
                *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(self) + 0x28) = 1; // dirtyFlag = 1
                LogInfo("[BOTS] Marked RaceScoreManager dirty after MP wreck (player=%u).", evPlayerId);
            }
        }
    }
}

void __fastcall Hook_RaceScoreManager_Update(void* self, void* edx, int32_t raceTimeMs) {
    if (self && raceTimeMs > 0) {
        auto* rsm = static_cast<uint8_t*>(self);
        uint8_t* gf = GetGameFlow();
        const bool isMpRaceActive = gf &&
                                    *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) == 6 &&
                                    *reinterpret_cast<uint32_t*>(rsm + 0x18) != 0;

        if (isMpRaceActive && IsHostActive(GetSession())) {
            uint8_t* playerHost = *reinterpret_cast<uint8_t**>(gf + kOff_GameFlow_PlayerHost);
            auto** rpsBegin = *reinterpret_cast<uint8_t***>(rsm + 0x08);
            auto** rpsEnd   = *reinterpret_cast<uint8_t***>(rsm + 0x0C);

            if (playerHost && rpsBegin && rpsEnd && rpsEnd > rpsBegin) {
                auto** allBegin = *reinterpret_cast<uint8_t***>(playerHost + kOff_PlayerHost_AllBegin);
                auto** allEnd   = *reinterpret_cast<uint8_t***>(playerHost + kOff_PlayerHost_AllEnd);
                const int numPlayers = (allBegin && allEnd && allEnd > allBegin)
                                           ? static_cast<int>(allEnd - allBegin)
                                           : 0;

                int unfinishedHumans = 0;
                int unfinishedBotSlots[kMaxSlots]{};
                int unfinishedBotsCount = 0;
                int totalBots = 0;

                for (auto** it = rpsBegin; it < rpsEnd; ++it) {
                    uint8_t* rps = *it;
                    if (!rps) {
                        continue;
                    }
                    const int32_t slot = *reinterpret_cast<int32_t*>(rps + 0x04);
                    if (slot < 0 || slot >= numPlayers) {
                        continue;
                    }
                    uint8_t* player = allBegin[slot];
                    if (!player) {
                        continue;
                    }
                    const int32_t pType = *reinterpret_cast<int32_t*>(player + kOff_Player_Type);
                    const bool isDisconnected = *reinterpret_cast<uint8_t*>(rps + 0x34) != 0;
                    const bool isFinished     = *reinterpret_cast<uint8_t*>(rps + 0x38) != 0;
                    const bool isDNF          = *reinterpret_cast<uint8_t*>(rps + 0x39) != 0;
                    const bool done           = isFinished || isDNF || isDisconnected;

                    if (pType == 4) {
                        ++totalBots;
                        if (!done && unfinishedBotsCount < kMaxSlots) {
                            unfinishedBotSlots[unfinishedBotsCount++] = slot;
                        }
                    } else if (pType == 1 || pType == 2) {
                        if (!done) {
                            ++unfinishedHumans;
                        }
                    }
                }

                if (totalBots > 0 && unfinishedHumans == 0 && unfinishedBotsCount > 0) {
                    if (g_allHumansDoneTimeMs < 0) {
                        g_allHumansDoneTimeMs = raceTimeMs;
                        LogInfo("[BOTS] All human players done at %d ms; %d AI bot(s) still racing (grace=%d ms).",
                                raceTimeMs, unfinishedBotsCount, kBotFinishGraceMs);
                    } else if (!g_forcedBotDnfSent && (raceTimeMs - g_allHumansDoneTimeMs) >= kBotFinishGraceMs) {
                        g_forcedBotDnfSent = true;
                        for (int k = 0; k < unfinishedBotsCount; ++k) {
                            FO2Event ev{};
                            ev.id = 0x178E; // DNF (network-replicated category 0x20)
                            ev.category = 0;
                            ev.playerId = static_cast<uint32_t>(unfinishedBotSlots[k] + 1);
                            ev.time = static_cast<uint32_t>(raceTimeMs);
                            ev.param = 0;
                            CallQueueEvent(&ev, 0);
                            LogInfo("[BOTS] Grace expired -> queued DNF (0x178E) for AI slot=%d at %d ms.",
                                    unfinishedBotSlots[k], raceTimeMs);
                        }
                        *reinterpret_cast<uint32_t*>(rsm + 0x28) = 1; // dirtyFlag = 1
                    }
                } else {
                    g_allHumansDoneTimeMs = -1;
                    g_forcedBotDnfSent = false;
                }
            }
        }
    }

    g_orig_RaceScoreManager_Update(self, edx, raceTimeMs);
}

// In Multiplayer Race & Derby (GameRules != 2), ScoreManager listens on NetworkEventManager
// while IngameHUD listens on local EventManager. When a locally-simulated AI bot is the last
// racer to finish/wreck/DNF, local EventManager dispatches 0x178B/0x178E to IngameHUD BEFORE
// NetworkEventManager delivers it to ScoreManager. IngameHUD checks IsRaceDone() (0x004924C0),
// gets false (stale ScoreManager), and ignores the event. Later ScoreManager calls EndRace(),
// setting HUD remaining to 0/8 and GameFlow->State to 9, yet IngameHUD stays in Spectator Mode
// forever because nobody ever sends 0x07E3 (playerId=4 -> Show Final Results).
void EnsureHudResultsShownAfterEndRace(const char* source) {
    uint8_t* gf = GetGameFlow();
    if (!gf || *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) != 6) {
        return;
    }
    uint8_t* hud = *reinterpret_cast<uint8_t**>(kAddr_IngameHudPtr);
    if (!hud) {
        return;
    }
    const int32_t hudMode     = *reinterpret_cast<int32_t*>(hud + 0x08);
    const int32_t hudState    = *reinterpret_cast<int32_t*>(hud + 0x10);
    const int32_t hudMenuOpen = *reinterpret_cast<int32_t*>(hud + 0x2C);
    auto** timersBegin        = *reinterpret_cast<void***>(hud + 0xDC);
    auto** timersEnd          = *reinterpret_cast<void***>(hud + 0xE0);
    const int timersCount     = (timersBegin && timersEnd && timersEnd >= timersBegin)
                                    ? static_cast<int>(timersEnd - timersBegin)
                                    : 0;

    LogInfo("[BOTS] %s post-EndRace HUD state=%d mode=%d menuOpen=%d finishTimers=%d",
            source, hudState, hudMode, hudMenuOpen, timersCount);

    // If results are not already shown/exiting and no pending 0x138D finish timer will show them,
    // queue 0x07E3 (playerId=4) just like IngameHUD's own 0x00493F83 path.
    if (hudState != 2 && hudState != 4 && timersCount == 0) {
        FO2Event ev{};
        ev.id = 0x07E3;
        ev.category = 0;
        ev.playerId = 4; // Show Final Results & Continue-to-Lobby screen
        ev.time = 0xFFFF;
        ev.param = 0;
        CallQueueEvent(&ev, 0);
        LogInfo("[BOTS] %s queued 0x07E3 (param=4) to open MP race results screen.", source);
    }
}

void __fastcall Hook_RaceScoreManager_EndRace(void* self, void* edx, int32_t arg) {
    LogInfo("[BOTS] RaceScoreManager::EndRace(arg=%d) triggered!", arg);
    g_allHumansDoneTimeMs = -1;
    g_forcedBotDnfSent = false;
    g_orig_RaceScoreManager_EndRace(self, edx, arg);
    EnsureHudResultsShownAfterEndRace("RaceScoreManager");
}

void __fastcall Hook_DerbyScoreManager_EndRace(void* self, void* edx, int32_t arg) {
    LogInfo("[BOTS] DerbyScoreManager::EndRace(arg=%d) triggered!", arg);
    g_allHumansDoneTimeMs = -1;
    g_forcedBotDnfSent = false;
    g_orig_DerbyScoreManager_EndRace(self, edx, arg);
    EnsureHudResultsShownAfterEndRace("DerbyScoreManager");
}

// ============================================================================
// Session Lifecycle Hooks
// ============================================================================

void __fastcall Hook_Session_StartRace(void* self, void* edx) {
    g_orig_Session_StartRace(self, edx);
    auto* sess = static_cast<uint8_t*>(self);
    MirrorHostStatusToBots(sess);
    if (IsHostActive(sess)) {
        SteamBridge::Instance().SetHostInRace(true);
    }
}

uint8_t __fastcall Hook_Session_Update(void* self, void* edx, int dt) {
    const uint8_t ret = g_orig_Session_Update(self, edx, dt);
    auto* sess = static_cast<uint8_t*>(self);
    MirrorHostStatusToBots(sess);
    if (IsHostActive(sess)) {
        const uint8_t flags = *reinterpret_cast<uint8_t*>(sess + kOff_Session_Flags);
        SteamBridge::Instance().SetHostInRace((flags & 0x18) != 0);
    }
    return ret;
}

void __fastcall Hook_Session_DeleteSession(void* self, void* edx) {
    SteamBridge::Instance().SetHostInRace(false);
    ClearAllBotsInternal(static_cast<uint8_t*>(self));
    g_orig_Session_DeleteSession(self, edx);
}

template <typename FnPtr>
bool CreateAddrHookOnly(const char* name, uintptr_t addr, FnPtr detour, FnPtr* orig) {
    MH_STATUS st = MH_CreateHook(reinterpret_cast<LPVOID>(addr),
                                 reinterpret_cast<LPVOID>(detour),
                                 reinterpret_cast<LPVOID*>(orig));
    if (st != MH_OK) {
        LogInfo("[BOTS] MH_CreateHook(%s @ 0x%08X) failed: %d",
                name, static_cast<unsigned>(addr), static_cast<int>(st));
        return false;
    }
    return true;
}

using FnNakedVoid = void(__cdecl*)();
FnNakedVoid g_orig_EnqueueKeyEvent = nullptr;

void __stdcall FixUnicodeKeyEvent(uint32_t* args) {
    if (!args) {
        return;
    }
    // Keyboard ring-buffer entry pushed by FlatOut2's WM_KEYDOWN handler:
    //   args[0] = charCode from ToAscii (single-byte CP1251/ANSI or 0)
    //   args[1] = vkCode
    //   args[2] = flags (0 on char path, lParam on non-char path)
    //   args[3] = UTF-16 wchar_t from ToUnicode (0 if ToUnicode != 1)
    // TextEdit::ProcessKeyQueue (0x005490E6) mistakenly reads args[0] instead of
    // args[3] even though TextEdit and TextChat are native UTF-16 std::wstring.
    uint32_t unicodeCh = args[3] & 0xFFFFU;
    if (unicodeCh == 0x0451U) {
        unicodeCh = 0x0435U; // 'ё' -> 'е' (FlatOut 2's bitmap font lacks 0x0451 glyph)
    } else if (unicodeCh == 0x0401U) {
        unicodeCh = 0x0415U; // 'Ё' -> 'Е' (FlatOut 2's bitmap font lacks 0x0401 glyph)
    }
    if (unicodeCh != 0) {
        args[0] = unicodeCh;
        args[2] = 0;
    }
}

__declspec(naked) void Hook_EnqueueKeyEvent() {
    __asm {
        push eax
        push ecx
        push edx
        lea eax, [esp + 16]
        push eax
        call FixUnicodeKeyEvent
        pop edx
        pop ecx
        pop eax
        jmp dword ptr [g_orig_EnqueueKeyEvent]
    }
}

bool EnableAddrHook(const char* name, uintptr_t addr) {
    MH_STATUS st = MH_EnableHook(reinterpret_cast<LPVOID>(addr));
    if (st != MH_OK) {
        LogInfo("[BOTS] MH_EnableHook(%s @ 0x%08X) failed: %d",
                name, static_cast<unsigned>(addr), static_cast<int>(st));
        return false;
    }
    return true;
}

} // namespace

bool InstallBotHooks() {
    if (g_botHooksInstalled.load()) {
        return true;
    }

    if (!IsSupportedSteamFlatOut2()) {
        LogInfo("[BOTS] FlatOut2.exe binary signature mismatch; bot hooks skipped.");
        return false;
    }

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        LogInfo("[BOTS] MH_Initialize failed: %d", static_cast<int>(st));
        return false;
    }

    bool ok = true;
    ok &= CreateAddrHookOnly("lua_load", kAddr_lua_load, &Hook_lua_load, &g_orig_lua_load);
    ok &= CreateAddrHookOnly("GameFlow::CreatePlayers", kAddr_GameFlow_CreatePlayers, &Hook_GameFlow_CreatePlayers, &g_orig_GameFlow_CreatePlayers);
    ok &= CreateAddrHookOnly("RaceScoreManager::OnEvent", kAddr_RaceScoreManager_OnEvent, &Hook_RaceScoreManager_OnEvent, &g_orig_RaceScoreManager_OnEvent);
    ok &= CreateAddrHookOnly("RaceScoreManager::Update", kAddr_RaceScoreManager_Update, &Hook_RaceScoreManager_Update, &g_orig_RaceScoreManager_Update);
    ok &= CreateAddrHookOnly("RaceScoreManager::EndRace", kAddr_RaceScoreManager_EndRace, &Hook_RaceScoreManager_EndRace, &g_orig_RaceScoreManager_EndRace);
    ok &= CreateAddrHookOnly("DerbyScoreManager::EndRace", kAddr_DerbyScoreManager_EndRace, &Hook_DerbyScoreManager_EndRace, &g_orig_DerbyScoreManager_EndRace);
    ok &= CreateAddrHookOnly("NetworkPlayerHost::OnStart", kAddr_NetPlayerHost_OnStart, &Hook_NetPlayerHost_OnStart, &g_orig_NetPlayerHost_OnStart);
    ok &= CreateAddrHookOnly("NetworkPlayerHost::Shutdown", kAddr_NetPlayerHost_Shutdown, &Hook_NetPlayerHost_Shutdown, &g_orig_NetPlayerHost_Shutdown);
    ok &= CreateAddrHookOnly("NetworkPlayerHost::UpdateNetwork", kAddr_NetPlayerHost_UpdateNet, &Hook_NetPlayerHost_UpdateNet, &g_orig_NetPlayerHost_UpdateNet);
    ok &= CreateAddrHookOnly("Session::Update", kAddr_Session_Update, &Hook_Session_Update, &g_orig_Session_Update);
    ok &= CreateAddrHookOnly("Session::DeleteSession", kAddr_Session_DeleteSession, &Hook_Session_DeleteSession, &g_orig_Session_DeleteSession);
    ok &= CreateAddrHookOnly("Session::StartRace", kAddr_Session_StartRace, &Hook_Session_StartRace, &g_orig_Session_StartRace);
    ok &= CreateAddrHookOnly("Keyboard::EnqueueKeyEvent", kAddr_Keyboard_EnqueueKeyEvent, &Hook_EnqueueKeyEvent, &g_orig_EnqueueKeyEvent);

    if (ok) {
        ok &= EnableAddrHook("lua_load", kAddr_lua_load);
        ok &= EnableAddrHook("GameFlow::CreatePlayers", kAddr_GameFlow_CreatePlayers);
        ok &= EnableAddrHook("RaceScoreManager::OnEvent", kAddr_RaceScoreManager_OnEvent);
        ok &= EnableAddrHook("RaceScoreManager::Update", kAddr_RaceScoreManager_Update);
        ok &= EnableAddrHook("RaceScoreManager::EndRace", kAddr_RaceScoreManager_EndRace);
        ok &= EnableAddrHook("DerbyScoreManager::EndRace", kAddr_DerbyScoreManager_EndRace);
        ok &= EnableAddrHook("NetworkPlayerHost::OnStart", kAddr_NetPlayerHost_OnStart);
        ok &= EnableAddrHook("NetworkPlayerHost::Shutdown", kAddr_NetPlayerHost_Shutdown);
        ok &= EnableAddrHook("NetworkPlayerHost::UpdateNetwork", kAddr_NetPlayerHost_UpdateNet);
        ok &= EnableAddrHook("Session::Update", kAddr_Session_Update);
        ok &= EnableAddrHook("Session::DeleteSession", kAddr_Session_DeleteSession);
        ok &= EnableAddrHook("Session::StartRace", kAddr_Session_StartRace);
        ok &= EnableAddrHook("Keyboard::EnqueueKeyEvent", kAddr_Keyboard_EnqueueKeyEvent);
    }

    g_botHooksInstalled.store(ok);
    LogInfo("[BOTS] Engine & native UI bot hooks installed (ok=%d).", ok ? 1 : 0);
    return ok;
}

void RemoveBotHooks() {
    if (!g_botHooksInstalled.exchange(false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        g_bots.clear();
    }
    SetMultiplayerBotSkinPatch(false);
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_lua_load));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_GameFlow_CreatePlayers));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_RaceScoreManager_OnEvent));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_RaceScoreManager_Update));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_RaceScoreManager_EndRace));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_DerbyScoreManager_EndRace));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_NetPlayerHost_OnStart));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_NetPlayerHost_Shutdown));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_NetPlayerHost_UpdateNet));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_Session_Update));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_Session_DeleteSession));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_Session_StartRace));
    MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_Keyboard_EnqueueKeyEvent));
    LogInfo("[BOTS] Bot hooks removed.");
}

} // namespace fo2mp
