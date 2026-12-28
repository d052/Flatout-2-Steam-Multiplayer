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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <random>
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
constexpr uintptr_t kAddr_GameFlow_CreatePlayers       = 0x0045DA40;
constexpr uintptr_t kAddr_GameFlow_CountPlayersType    = 0x0045DC80;
constexpr uintptr_t kAddr_GameFlow_AssignStartPositions = 0x0045E1D0;
constexpr uintptr_t kAddr_ApplyCarUpgrades             = 0x004682A0;
constexpr uintptr_t kAddr_Race_LoadCars                = 0x00470C20;
constexpr uintptr_t kAddr_Race_StepPhysics             = 0x004725C0;
constexpr uintptr_t kAddr_Race_UpdateDamageQueues      = 0x004729B0;
constexpr uintptr_t kAddr_HUD_RenderPositionsList      = 0x004BD610;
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
constexpr uintptr_t kAddr_ReplPlayer_DisconnectPeer  = 0x004FAF20;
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
constexpr uintptr_t kAddr_lua_pushstring             = 0x005B4790;
constexpr uintptr_t kAddr_lua_pushcclosure           = 0x005B48A0;
constexpr uintptr_t kAddr_lua_pushboolean            = 0x005B49C0;
constexpr uintptr_t kAddr_lua_setfield               = 0x005B4E70;
constexpr uintptr_t kAddr_lua_load                   = 0x005B53B0;

// Struct offsets
constexpr size_t kOff_GameFlow_Mode                  = 0x464;
constexpr size_t kOff_GameFlow_GameRules             = 0x4AC;
constexpr size_t kOff_GameFlow_PlayerInfo_Orig       = 0x5F4;
constexpr size_t kOff_GameFlow_PlayerInfo_Ext        = 0x4130;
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

constexpr int kMaxSlots = 16;
std::atomic<bool> g_slotExpansionActive{false};

inline size_t GetPlayerInfoOffset() {
    return g_slotExpansionActive.load() ? kOff_GameFlow_PlayerInfo_Ext : kOff_GameFlow_PlayerInfo_Orig;
}

inline int GetEffectiveMaxSlots() {
    return g_slotExpansionActive.load() ? kMaxSlots : 8;
}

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
using fn_lua_pushstring_t   = void(__cdecl*)(lua_State*, const char*);
using fn_lua_pushcclosure_t = void(__cdecl*)(lua_State*, lua_CFunction, int);
using fn_lua_pushboolean_t  = void(__cdecl*)(lua_State*, int);
using fn_lua_setfield_t     = void(__cdecl*)(lua_State*, int, const char*);
using fn_lua_load_t         = int(__cdecl*)(lua_State*, lua_Reader, void*, const char*);

using fn_GameFlow_CreatePlayers_t    = void(__stdcall*)(void* gf);
using fn_RemotePlayer_OnPacket_t     = void(__fastcall*)(void* self, void* edx, const uint8_t* pkt);
using fn_RemotePlayer_StepResync_t   = void(__stdcall*)(void* rp);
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
fn_RemotePlayer_OnPacket_t    g_orig_RemotePlayer_OnPacket  = nullptr;
fn_RemotePlayer_StepResync_t  g_orig_RemotePlayer_StepResync = nullptr;

struct RemoteNetDiag {
    DWORD lastLogMs = 0;
    uint32_t rxTotal = 0;
    uint32_t dropFuture = 0;
    uint32_t dropQueueFull = 0;
    uint32_t resyncCalls = 0;
    uint32_t resyncPositiveDt = 0;
    int32_t dtMin = 999999;
    int32_t dtMax = -999999;
    int64_t dtSum = 0;
    int32_t resyncDtMax = -999999;
    float maxPosJumpM = 0.0f;
    int32_t lastRaceTime = 0;
    int32_t lastPktTime = 0;
    int32_t lastCar9394 = 0;
};
RemoteNetDiag g_rpDiag{};

void __fastcall Hook_RemotePlayer_OnPacket(void* self, void* edx, const uint8_t* pkt) {
    if (self && pkt) {
        auto* rp = static_cast<uint8_t*>(self);
        const int32_t raceTime = *reinterpret_cast<int32_t*>(rp + 0x3B0);
        int32_t pktTime = 0;
        std::memcpy(&pktTime, pkt + 3, 4);
        const int32_t dt = raceTime - pktTime;

        const uint8_t* qBegin = *reinterpret_cast<uint8_t**>(rp + 0x730);
        const uint8_t* qEnd   = *reinterpret_cast<uint8_t**>(rp + 0x734);
        const int qCount = (qBegin && qEnd && qEnd >= qBegin) ? static_cast<int>((qEnd - qBegin) / 0x38) : 0;

        ++g_rpDiag.rxTotal;
        if (pktTime > raceTime + 1000) ++g_rpDiag.dropFuture;
        else if (qCount >= 3) ++g_rpDiag.dropQueueFull;

        if (dt < g_rpDiag.dtMin) g_rpDiag.dtMin = dt;
        if (dt > g_rpDiag.dtMax) g_rpDiag.dtMax = dt;
        g_rpDiag.dtSum += dt;
        g_rpDiag.lastRaceTime = raceTime;
        g_rpDiag.lastPktTime = pktTime;
        uint8_t* car = *reinterpret_cast<uint8_t**>(rp + 0x33C);
        if (car) g_rpDiag.lastCar9394 = *reinterpret_cast<int32_t*>(car + 0x9394);

        const DWORD now = GetTickCount();
        if (g_rpDiag.lastLogMs == 0) g_rpDiag.lastLogMs = now;
        if (now - g_rpDiag.lastLogMs >= 5000 && g_rpDiag.rxTotal > 0) {
            const int32_t dtAvg = static_cast<int32_t>(g_rpDiag.dtSum / g_rpDiag.rxTotal);
            LogInfo("[NETDIAG] RemotePlayer(5s): rx=%u dropFut=%u dropQFull=%u | dt(race-pkt)=[%d..%d] avg=%d ms | resync=%u (dt>0:%u maxDt=%d maxJump=%.2fm) | rt=%d pt=%d c9394=%d",
                    g_rpDiag.rxTotal, g_rpDiag.dropFuture, g_rpDiag.dropQueueFull,
                    g_rpDiag.dtMin, g_rpDiag.dtMax, dtAvg,
                    g_rpDiag.resyncCalls, g_rpDiag.resyncPositiveDt, g_rpDiag.resyncDtMax, g_rpDiag.maxPosJumpM,
                    g_rpDiag.lastRaceTime, g_rpDiag.lastPktTime, g_rpDiag.lastCar9394);
            g_rpDiag = RemoteNetDiag{};
            g_rpDiag.lastLogMs = now;
        }
    }
    g_orig_RemotePlayer_OnPacket(self, edx, pkt);
}

void __stdcall Hook_RemotePlayer_StepResync(void* rpPtr) {
    float oldX = 0.0f, oldY = 0.0f, oldZ = 0.0f;
    uint8_t* car = nullptr;
    if (rpPtr) {
        auto* rp = static_cast<uint8_t*>(rpPtr);
        const int32_t raceTime = *reinterpret_cast<int32_t*>(rp + 0x3B0);
        const int32_t pktTime  = *reinterpret_cast<int32_t*>(rp + 0x6F7);
        const int32_t dt = raceTime - pktTime;
        ++g_rpDiag.resyncCalls;
        if (dt > 0) ++g_rpDiag.resyncPositiveDt;
        if (dt > g_rpDiag.resyncDtMax) g_rpDiag.resyncDtMax = dt;
        car = *reinterpret_cast<uint8_t**>(rp + 0x33C);
        if (car) {
            oldX = *reinterpret_cast<float*>(car + 0x1E0);
            oldY = *reinterpret_cast<float*>(car + 0x1E4);
            oldZ = *reinterpret_cast<float*>(car + 0x1E8);
        }
    }
    g_orig_RemotePlayer_StepResync(rpPtr);
    if (car) {
        const float dx = *reinterpret_cast<float*>(car + 0x1E0) - oldX;
        const float dy = *reinterpret_cast<float*>(car + 0x1E4) - oldY;
        const float dz = *reinterpret_cast<float*>(car + 0x1E8) - oldZ;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist > g_rpDiag.maxPosJumpM && dist < 500.0f) {
            g_rpDiag.maxPosJumpM = dist;
        }
    }
}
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

bool PatchDword(uintptr_t addr, uint32_t expected, uint32_t value) {
    auto* ptr = reinterpret_cast<uint32_t*>(addr);
    if (*ptr == value) {
        return true;
    }
    if (*ptr != expected) {
        return false;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(ptr, sizeof(uint32_t), PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    *ptr = value;
    FlushInstructionCache(GetCurrentProcess(), ptr, sizeof(uint32_t));
    DWORD unused = 0;
    VirtualProtect(ptr, sizeof(uint32_t), oldProt, &unused);
    return true;
}

__declspec(naked) void Stub_SetupCarUpgrades_LoadUpgrades() {
    __asm {
        imul eax, eax, 0x44
        mov eax, dword ptr [eax + ebp + 0x4158]
        push 0x0045DFF6
        ret
    }
}

__declspec(naked) void Stub_HUD_InitLeaderboard_Clamp8() {
    __asm {
        sar edi, 2
        cmp edi, 8
        jle ok
        mov edi, 8
    ok:
        push eax
        mov dword ptr [esp + 0x20], edi
        push 0x004B7CCB
        ret
    }
}

__declspec(naked) void Stub_Player_CollisionCredit_Clamp8() {
    __asm {
        dec edi
        cmp edi, 8
        jl ok
        and edi, 7
    ok:
        lea esi, [edi + 0x31]
        imul esi, esi, 0x1C
        push 0x0046E481
        ret
    }
}

void* g_derbySortBuf[32]{};

__declspec(naked) void Stub_DerbyScore_SortBuf32() {
    __asm {
        lea ecx, g_derbySortBuf
        lea eax, [ecx + 128]
        push 0x0047B386
        ret
    }
}

void* g_peerStreamBufs[32][32]{};
volatile LONG g_peerStreamBufIdx = 0;

void** __stdcall AllocPeerStreamBuf32() {
    const uint32_t idx = static_cast<uint32_t>(InterlockedIncrement(&g_peerStreamBufIdx) - 1) & 31u;
    return g_peerStreamBufs[idx];
}

// PeerConnection::ctor (0x00508E85) initializes m_streams (begin/end/cap at +0x34/+0x38/+0x3C)
// to an 8-pointer inline buffer [+0x40..+0x60]. With >8 local car streams (e.g. host + 13 bots),
// AddStream overflows into PeerConnection+0x60+ and crashes at 0x00509FE2 on the network thread.
// Redirect each PeerConnection's m_streams to a 32-pointer buffer.
__declspec(naked) void Stub_PeerConn_InitStreams32() {
    __asm {
        push eax
        call AllocPeerStreamBuf32
        mov ecx, eax
        lea edx, [ecx + 128]
        mov dword ptr [ebp + 0x34], ecx
        mov dword ptr [ebp + 0x38], ecx
        mov dword ptr [ebp + 0x3C], edx
        pop eax
        push 0x00508E94
        ret
    }
}

// GameSpy SB2 browser (0x0051AEA3..0x0051AED5) widens 8-bit hostname bytes into std::wstring
// using naive Latin-1 zero-extension (wstr[i] = (uint8_t)str[i]), corrupting UTF-8 Cyrillic/Unicode.
// Decode UTF-8 -> UTF-16 into the already-allocated std::wstring buffer at [sp+0x24] (len <= srcLen).
void __stdcall ConvertSb2HostnameUtf8(uint8_t* sp) {
    const uint32_t srcLen = *reinterpret_cast<const uint32_t*>(sp + 0x54);
    const uint32_t srcRes = *reinterpret_cast<const uint32_t*>(sp + 0x58);
    const char* src = (srcRes >= 0x10)
        ? *reinterpret_cast<const char* const*>(sp + 0x44)
        : reinterpret_cast<const char*>(sp + 0x44);

    const uint32_t dstRes = *reinterpret_cast<const uint32_t*>(sp + 0x3C);
    wchar_t* dst = (dstRes >= 8)
        ? *reinterpret_cast<wchar_t* const*>(sp + 0x28)
        : reinterpret_cast<wchar_t*>(sp + 0x28);

    if (!src || !dst || srcLen == 0) {
        return;
    }

    const int wlen = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        src, static_cast<int>(srcLen),
        dst, static_cast<int>(srcLen));
    if (wlen > 0 && static_cast<uint32_t>(wlen) <= srcLen) {
        dst[wlen] = L'\0';
        *reinterpret_cast<uint32_t*>(sp + 0x38) = static_cast<uint32_t>(wlen);
        return;
    }

    for (uint32_t i = 0; i < srcLen; ++i) {
        dst[i] = static_cast<wchar_t>(static_cast<uint8_t>(src[i]));
    }
    dst[srcLen] = L'\0';
    *reinterpret_cast<uint32_t*>(sp + 0x38) = srcLen;
}

__declspec(naked) void Stub_Sb2Hostname_Utf8ToWide() {
    __asm {
        pushad
        lea eax, [esp + 32]
        push eax
        call ConvertSb2HostnameUtf8
        popad
        push 0x0051AED5
        ret
    }
}

using FnHudRenderPositionsList = void(__stdcall*)(void* hud, void* player, float x, float y);
FnHudRenderPositionsList g_orig_HudRenderPositionsList = nullptr;

void __stdcall Hook_HUD_RenderPositionsList(void* hud, void* player, float x, float y) {
    uint8_t* gf = *reinterpret_cast<uint8_t**>(kAddr_GameFlowPtr);
    if (gf && g_slotExpansionActive.load()) {
        auto** begin = *reinterpret_cast<uint8_t***>(gf + 0x9BC);
        auto** end   = *reinterpret_cast<uint8_t***>(gf + 0x9C0);
        const int n = (begin && end && end > begin) ? static_cast<int>(end - begin) : 0;
        if (n > 8) {
            // Skip the hardcoded 8-row corner name list (whose stack arrays overflow when rank > 8).
            return;
        }
    }
    if (g_orig_HudRenderPositionsList) {
        g_orig_HudRenderPositionsList(hud, player, x, y);
    }
}

int __stdcall CountPlayersOfType16Impl(uint8_t* gf, int32_t wantType) {
    if (!gf) {
        return 0;
    }
    const size_t baseOff = GetPlayerInfoOffset();
    const int limit = GetEffectiveMaxSlots();
    int count = 0;
    for (int i = 0; i < limit; ++i) {
        if (*reinterpret_cast<int32_t*>(gf + baseOff + static_cast<size_t>(i) * kStride_PlayerInfo + 0x2C) == wantType) {
            ++count;
        }
    }
    return count;
}

using FnCountPlayersType = void(__cdecl*)();
FnCountPlayersType g_orig_CountPlayersType = nullptr;

__declspec(naked) void Hook_GameFlow_CountPlayersType() {
    __asm {
        push ecx
        push edx
        push ecx
        push edx
        call CountPlayersOfType16Impl
        pop edx
        pop ecx
        ret
    }
}

using FnAssignStartPositions = void(__stdcall*)(uint8_t* gf);
FnAssignStartPositions g_orig_AssignStartPositions = nullptr;

using FnRaceLoadCars = void(__cdecl*)();
FnRaceLoadCars g_orig_RaceLoadCars = nullptr;

static void CallLoadCar(void* loadingScreen, void* player) {
    __asm {
        push ebx
        mov ebx, loadingScreen
        push 0
        push player
        mov eax, 0x0046B670
        call eax
        pop ebx
    }
}

static void CallAttachCarToTrack(void* car, void* track) {
    __asm {
        push track
        push car
        mov eax, 0x0042FDB0
        call eax
    }
}

static void CallLoadingTick(void* loadingScreen, float progress) {
    __asm {
        push esi
        mov esi, loadingScreen
        push progress
        mov eax, 0x0057CCA0
        call eax
        pop esi
    }
}

static void CallTrackPostCars(void* trackSubObj) {
    __asm {
        mov eax, trackSubObj
        mov ecx, 0x0058F1A0
        call ecx
    }
}

struct TrackStartpoint {
    float pos[3];
    float pad;
    float mat[4][4];
};
static_assert(sizeof(TrackStartpoint) == 0x50, "TrackStartpoint must be 0x50 bytes");

static void ExpandTrackStartpointsInMemory(uint8_t* track) {
    if (!track) {
        return;
    }
    auto* numSpPtr = reinterpret_cast<int32_t*>(track + 0x4E00);
    const int32_t numSp = *numSpPtr;
    if (numSp < 4 || numSp >= kMaxSlots) {
        return;
    }
    auto* sp = reinterpret_cast<TrackStartpoint*>(track + 0x2EC0);

    // Detect derby (inward-facing ring) vs race (parallel grid rows) via dot product of forward vectors.
    const float fx0 = sp[0].mat[2][0], fz0 = sp[0].mat[2][2];
    const float fxL = sp[numSp - 1].mat[2][0], fzL = sp[numSp - 1].mat[2][2];
    const float dot = fx0 * fxL + fz0 * fzL;
    const bool isDerby = (dot < 0.5f);

    if (!isDerby && numSp == 8) {
        // Race grid: extrapolate rows 5..8 cleanly behind row 4 using the exact row-to-row vector.
        float stepEven[3] = {
            (sp[6].pos[0] - sp[0].pos[0]) / 3.0f,
            (sp[6].pos[1] - sp[0].pos[1]) / 3.0f,
            (sp[6].pos[2] - sp[0].pos[2]) / 3.0f
        };
        float stepOdd[3] = {
            (sp[7].pos[0] - sp[1].pos[0]) / 3.0f,
            (sp[7].pos[1] - sp[1].pos[1]) / 3.0f,
            (sp[7].pos[2] - sp[1].pos[2]) / 3.0f
        };
        for (int i = 8; i < kMaxSlots; ++i) {
            sp[i] = sp[i - 2];
            const float* step = ((i & 1) == 0) ? stepEven : stepOdd;
            sp[i].pos[0] += step[0];
            sp[i].pos[1] += step[1] + 0.05f;
            sp[i].pos[2] += step[2];
        }
    } else {
        // Derby arena (or non-8 track): place outer ring 7.5m behind each inner slot.
        for (int i = numSp; i < kMaxSlots; ++i) {
            const int src = i % numSp;
            sp[i] = sp[src];
            float fx = sp[src].mat[2][0];
            float fz = sp[src].mat[2][2];
            float len = std::sqrt(fx * fx + fz * fz);
            if (len > 0.001f) {
                fx /= len;
                fz /= len;
            } else {
                fx = 0.0f;
                fz = 1.0f;
            }
            const float ring = static_cast<float>(i / numSp);
            sp[i].pos[0] -= fx * (7.5f * ring);
            sp[i].pos[1] += 0.15f;
            sp[i].pos[2] -= fz * (7.5f * ring);
        }
    }

    *numSpPtr = kMaxSlots;
    LogInfo("[BOTS] Expanded track startpoints in memory: %d -> %d (derby=%d)",
            numSp, kMaxSlots, isDerby ? 1 : 0);
}

struct SavedNetStream {
    uint8_t* player;
    void* stream;
    bool loggedCorrupt;
};
SavedNetStream g_savedNetStreams[kMaxSlots]{};
int g_savedNetStreamCount = 0;

void __stdcall RaceLoadCars16Impl(uint8_t* race, uint8_t* track) {
    ExpandTrackStartpointsInMemory(track);
    if (*reinterpret_cast<uint32_t*>(0x0069D4B8) != 0) {
        uint32_t tail = *reinterpret_cast<uint32_t*>(0x0069D4BC);
        uint8_t* head = *reinterpret_cast<uint8_t**>(0x0069D4AC);
        *reinterpret_cast<uint32_t*>(head + 4) = tail;
        *reinterpret_cast<uint32_t*>(0x0069D4BC) = *reinterpret_cast<uint32_t*>(0x0069D4B0);
    }
    *reinterpret_cast<uint32_t*>(0x0069D4AC) = 0x0069D4AC;
    *reinterpret_cast<uint32_t*>(0x0069D4B0) = 0x0069D4AC;
    *reinterpret_cast<uint32_t*>(0x0069D4B8) = 0;

    auto** begin = *reinterpret_cast<uint8_t***>(race + 0x14);
    auto** end   = *reinterpret_cast<uint8_t***>(race + 0x18);
    int count = (begin && end && end > begin) ? static_cast<int>(end - begin) : 0;
    if (count > 32) {
        count = 32;
    }

    uint8_t* sorted[32]{};
    for (int i = 0; i < count; ++i) {
        sorted[i] = begin[i];
    }
    if (count > 1) {
        auto cmp = reinterpret_cast<int(__cdecl*)(const void*, const void*)>(0x00470BE0);
        std::qsort(sorted, static_cast<size_t>(count), sizeof(uint8_t*), cmp);
    }

    if (count > 0) {
        uint8_t* loadingScreen = *reinterpret_cast<uint8_t**>(race + 0x10);
        for (int i = 0; i < count; ++i) {
            uint8_t* player = sorted[i];
            CallLoadCar(loadingScreen, player);
            void* car = *reinterpret_cast<void**>(player + 0x33C);
            CallAttachCarToTrack(car, track);
            *reinterpret_cast<uint32_t*>(loadingScreen + 0x2F4) = 0;
            CallLoadingTick(loadingScreen, 1.0f);
            *reinterpret_cast<uint32_t*>(loadingScreen + 0x210) = 0;
            int32_t cur = *reinterpret_cast<int32_t*>(loadingScreen + 0x0C) + 1;
            int32_t total = *reinterpret_cast<int32_t*>(loadingScreen + 0x08);
            *reinterpret_cast<int32_t*>(loadingScreen + 0x0C) = cur;
            if (cur >= total) {
                *reinterpret_cast<int32_t*>(loadingScreen + 0x0C) = total - 1;
                *reinterpret_cast<uint32_t*>(loadingScreen + 0x210) = 0x3F800000u;
            }
        }
    }

    void* renderer = *reinterpret_cast<void**>(0x008DA718);
    void** vtbl = *reinterpret_cast<void***>(renderer);
    using fn_getTex_t = void*(__thiscall*)(void*, int);
    void* res = reinterpret_cast<fn_getTex_t>(vtbl[0xF4 / 4])(renderer, 0x16);
    uint8_t* sub = track + 0x1BB0;
    *reinterpret_cast<void**>(sub + 0x10) = res;
    *reinterpret_cast<uint32_t*>(sub + 0x68) = 2;
    *reinterpret_cast<uint32_t*>(sub + 0x14) = 1;
    *reinterpret_cast<uint32_t*>(sub + 0x18) = 0;
    *reinterpret_cast<uint32_t*>(sub + 0x50) = 0;
    *reinterpret_cast<uint32_t*>(sub + 0x54) = 0;
    *reinterpret_cast<uint32_t*>(sub + 0x58) = 0;
    *reinterpret_cast<uint32_t*>(sub + 0x5C) = 0;
    *reinterpret_cast<uint8_t**>(0x008D81B0) = sub;
    CallTrackPostCars(track + 0x1A10);

    // Record each player's initial m_netCarStream (+0x6B4) allocated by Player::LoadCar
    g_savedNetStreamCount = 0;
    int nonNullStreams = 0;
    for (int i = 0; i < count && i < kMaxSlots; ++i) {
        uint8_t* p = begin[i];
        void* s = p ? *reinterpret_cast<void**>(p + 0x6B4) : nullptr;
        g_savedNetStreams[g_savedNetStreamCount++] = { p, s, false };
        if (s) {
            ++nonNullStreams;
        }
    }
    LogInfo("[BOTS] RaceLoadCars16: loaded %d cars cleanly (netStreams=%d).", count, nonNullStreams);
}

__declspec(naked) void Hook_Race_LoadCars() {
    __asm {
        mov ecx, [esp + 4]
        push ecx
        push eax
        call RaceLoadCars16Impl
        ret 4
    }
}

using FnRaceStepPhysics = void(__stdcall*)(uint8_t* race, int32_t baseTime, int32_t totalSteps, int32_t flag);
FnRaceStepPhysics g_orig_RaceStepPhysics = nullptr;

static void CallCarPreStep(void* car, void* physWorld) {
    __asm {
        mov eax, car
        push 0
        push physWorld
        mov ecx, 0x00429640
        call ecx
    }
}

static void CallCarMidStep(void* car) {
    __asm {
        push edi
        push esi
        mov edi, car
        mov eax, 0x00429BE0
        call eax
        lea esi, [edi + 0x340]
        mov eax, 0x00441090
        call eax
        pop esi
        pop edi
    }
}

static void CallWorldStep(void* physWorld, int32_t stepDelta) {
    __asm {
        push 0x3C23D70A
        push physWorld
        mov eax, 0x0056C850
        call eax
        mov eax, dword ptr ds:[0x008DA758]
        push eax
        mov ecx, 0x00591E50
        call ecx
        mov edx, stepDelta
        mov eax, 0x0058F0E0
        call eax
    }
}

static void CallCarPost1(void* car) {
    __asm {
        push ebx
        mov ebx, car
        mov eax, 0x0042B440
        call eax
        pop ebx
    }
}

static void CallCarPost2(void* car) {
    __asm {
        mov eax, car
        mov ecx, 0x0042B4C0
        call ecx
    }
}

static void CallCarPost3(void* car, void* physWorld) {
    __asm {
        push esi
        mov esi, car
        mov ecx, physWorld
        mov eax, 0x0042B550
        call eax
        pop esi
    }
}

static void CallCarPost4(void* car) {
    __asm {
        push ebx
        mov ebx, car
        mov eax, 0x0043E280
        call eax
        pop ebx
    }
}

static void CallCarPost5(void* car) {
    __asm {
        mov eax, car
        mov ecx, 0x0042B5D0
        call ecx
    }
}

void __stdcall Hook_Race_StepPhysics(uint8_t* race, int32_t baseTime, int32_t totalSteps, int32_t flag) {
    if (!race || !g_slotExpansionActive.load()) {
        if (g_orig_RaceStepPhysics) {
            g_orig_RaceStepPhysics(race, baseTime, totalSteps, flag);
        }
        return;
    }

    const int32_t singleMode = *reinterpret_cast<int32_t*>(race + 0x208A0);
    int count = 0;
    if (singleMode) {
        count = (*reinterpret_cast<int32_t*>(race + 0x2089C) > 0) ? 1 : 0;
    } else {
        auto** begin = *reinterpret_cast<uint8_t***>(race + 0x14);
        auto** end   = *reinterpret_cast<uint8_t***>(race + 0x18);
        count = (begin && end && end > begin) ? static_cast<int>(end - begin) : 0;
    }

    if (count <= 8) {
        if (g_orig_RaceStepPhysics) {
            g_orig_RaceStepPhysics(race, baseTime, totalSteps, flag);
        }
        return;
    }
    if (count > 32) {
        count = 32;
    }

    uint8_t* gf = *reinterpret_cast<uint8_t**>(kAddr_GameFlowPtr);
    const int32_t rules = gf ? *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_GameRules) : 0;
    if (rules == 3) {
        *reinterpret_cast<float*>(race + 0x9B0) = 1.0f;
    } else {
        float num = *reinterpret_cast<const float*>(0x0067DB74);
        float den = *reinterpret_cast<const float*>(0x0069C25C);
        *reinterpret_cast<float*>(race + 0x9B0) = num / den;
    }

    const uint32_t altMask = (*reinterpret_cast<int32_t*>(race + 0x20800) == 1) ? 0u : 0xFFFFFFFFu;

    uint8_t* players[32]{};
    uint8_t* cars[32]{};
    uint8_t* activeCars[32]{};

    auto** begin = *reinterpret_cast<uint8_t***>(race + 0x14);
    for (int i = 0; i < count; ++i) {
        uint8_t* p = begin[i];
        players[i] = p;
        uint8_t* c = p ? *reinterpret_cast<uint8_t**>(p + 0x33C) : nullptr;
        cars[i] = (c && *reinterpret_cast<uint8_t*>(c + 0x2924) != 0) ? c : nullptr;
    }

    if (totalSteps <= 0) {
        return;
    }

    uint8_t* physWorld = race + 0xA0;
    int32_t elapsed = 0;
    using fn_playerStep_t = void(__thiscall*)(void*, void*, uint32_t);
    using fn_carStd1_t    = void(__stdcall*)(void*);
    using fn_camUpdate_t  = void(__stdcall*)(void*, uint32_t);

    while (elapsed < totalSteps) {
        int32_t stepDelta = totalSteps - elapsed;
        if (stepDelta > 10) {
            stepDelta = 10;
        }
        elapsed += stepDelta;
        const int32_t curTime = elapsed + baseTime;
        uint8_t* evMgr = *reinterpret_cast<uint8_t**>(kAddr_EventManagerPtr);
        if (evMgr) {
            *reinterpret_cast<int32_t*>(evMgr + 0x245C) = curTime;
        }
        if (flag != 0 && curTime >= 0) {
            for (int i = 0; i < count; ++i) {
                *reinterpret_cast<int32_t*>(players[i] + 0x69C) = 0;
            }
            *reinterpret_cast<int32_t*>(race + 0x20898) = 1;
        }

        const uint32_t tickParity = *reinterpret_cast<uint32_t*>(race + 0x20800);
        for (int i = 0; i < count; ++i) {
            if (cars[i]) {
                uint32_t alt = ((~static_cast<uint32_t>(i)) ^ tickParity) & altMask & 1u;
                void** vtbl = *reinterpret_cast<void***>(players[i]);
                reinterpret_cast<fn_playerStep_t>(vtbl[0x14 / 4])(players[i], physWorld, alt);
            }
        }
        for (int i = 0; i < count; ++i) {
            if (cars[i]) {
                uint32_t alt = ((~static_cast<uint32_t>(i)) ^ tickParity) & altMask & 1u;
                void** vtbl = *reinterpret_cast<void***>(players[i]);
                reinterpret_cast<fn_playerStep_t>(vtbl[0x18 / 4])(players[i], physWorld, alt);
            }
        }
        for (int i = 0; i < count; ++i) {
            if (cars[i]) {
                uint32_t alt = ((~static_cast<uint32_t>(i)) ^ tickParity) & altMask & 1u;
                void** vtbl = *reinterpret_cast<void***>(players[i]);
                reinterpret_cast<fn_playerStep_t>(vtbl[0x1C / 4])(players[i], physWorld, alt);
            }
        }
        for (int i = 0; i < count; ++i) {
            if (cars[i]) {
                uint32_t alt = ((~static_cast<uint32_t>(i)) ^ tickParity) & altMask & 1u;
                void** vtbl = *reinterpret_cast<void***>(players[i]);
                reinterpret_cast<fn_playerStep_t>(vtbl[0x20 / 4])(players[i], physWorld, alt);
            }
        }
        for (int i = 0; i < count; ++i) {
            if (cars[i]) {
                CallCarPreStep(cars[i], physWorld);
            }
        }
        for (int i = 0; i < count; ++i) {
            if (cars[i]) {
                CallCarMidStep(cars[i]);
            }
        }

        CallWorldStep(physWorld, stepDelta);

        int activeCount = 0;
        for (int i = 0; i < count; ++i) {
            if (cars[i]) {
                activeCars[activeCount++] = cars[i];
            }
        }
        for (int i = 0; i < activeCount; ++i) {
            CallCarPost1(activeCars[i]);
        }
        for (int i = 0; i < activeCount; ++i) {
            CallCarPost2(activeCars[i]);
        }
        for (int i = 0; i < activeCount; ++i) {
            CallCarPost3(activeCars[i], physWorld);
        }
        for (int i = 0; i < activeCount; ++i) {
            if (*reinterpret_cast<uint8_t*>(activeCars[i] + 0x6AE4) == 0) {
                reinterpret_cast<fn_carStd1_t>(0x0043E050)(activeCars[i]);
            }
        }
        for (int i = 0; i < activeCount; ++i) {
            if (*reinterpret_cast<uint8_t*>(activeCars[i] + 0x6AE4) == 0) {
                reinterpret_cast<fn_carStd1_t>(0x0043E640)(activeCars[i]);
            }
        }
        for (int i = 0; i < activeCount; ++i) {
            if (*reinterpret_cast<uint8_t*>(activeCars[i] + 0x6AE4) == 0) {
                reinterpret_cast<fn_carStd1_t>(0x0043EAD0)(activeCars[i]);
            }
        }
        for (int i = 0; i < activeCount; ++i) {
            if (*reinterpret_cast<uint8_t*>(activeCars[i] + 0x6AE4) == 0) {
                CallCarPost4(activeCars[i]);
            }
        }
        for (int i = 0; i < activeCount; ++i) {
            CallCarPost5(activeCars[i]);
        }

        void* camMgr = *reinterpret_cast<void**>(0x008E8424);
        uint32_t camParam = *reinterpret_cast<uint32_t*>(race + 0x207C4);
        reinterpret_cast<fn_camUpdate_t>(0x004D6E70)(camMgr, camParam);
    }
}

using FnRaceUpdateDamageQueues = void(__cdecl*)();
FnRaceUpdateDamageQueues g_orig_RaceUpdateDamageQueues = nullptr;

// Returns true if handled (>8 cars), false to fall back to native 8-car ring buffers.
static bool __stdcall RaceUpdateDamageQueues16Impl(uint8_t* race) {
    if (!race || !g_slotExpansionActive.load()) {
        return false;
    }
    const int32_t singleMode = *reinterpret_cast<int32_t*>(race + 0x208A0);
    if (singleMode) {
        return false;
    }
    auto** begin = *reinterpret_cast<uint8_t***>(race + 0x14);
    auto** end   = *reinterpret_cast<uint8_t***>(race + 0x18);
    const int count = (begin && end && end > begin) ? static_cast<int>(end - begin) : 0;
    if (count <= 8) {
        return false;
    }

    // Native Race::UpdateDamageQueues (0x004729B0) uses two fixed 8-slot ring buffers
    // (Race+0x209A8 / 0x209E0). With >8 colliding cars (e.g., 15-car Derby), pushing a
    // 9th car evicts the oldest entry WITHOUT clearing Car+0x6AA4 (m_damageQueued),
    // leaving evicted cars permanently invulnerable. Enable damage/deform directly for
    // every colliding car instead.
    for (int i = 0; i < count; ++i) {
        uint8_t* player = begin[i];
        if (!player) {
            continue;
        }
        uint8_t* car = *reinterpret_cast<uint8_t**>(player + 0x33C);
        if (!car || *reinterpret_cast<uint8_t*>(car + 0x2924) == 0) {
            continue;
        }
        *reinterpret_cast<int32_t*>(car + 0x6AA4) = 0;
        *reinterpret_cast<int32_t*>(car + 0x6AAC) = 0;

        uint8_t* collVec = *reinterpret_cast<uint8_t**>(car + 0x2F0);
        const bool hasCollisions = collVec &&
            (*reinterpret_cast<void**>(collVec) != *reinterpret_cast<void**>(collVec + 4));
        if (hasCollisions) {
            *reinterpret_cast<int32_t*>(car + 0x6AA8) = 1;
        } else if (*reinterpret_cast<int32_t*>(car + 0x1C0C) != 0) {
            *reinterpret_cast<int32_t*>(car + 0x6AB0) = 1;
        }
    }
    return true;
}

__declspec(naked) void Hook_Race_UpdateDamageQueues() {
    __asm {
        push ecx
        push edx
        push esi
        call RaceUpdateDamageQueues16Impl
        test al, al
        pop edx
        pop ecx
        jnz handled
        jmp dword ptr [g_orig_RaceUpdateDamageQueues]
    handled:
        ret
    }
}

static void MtRefill(void* rng) {
    __asm {
        mov eax, rng
        mov ecx, 0x00529CB0
        call ecx
    }
}

static uint32_t MtNext(uint8_t* rng) {
    auto* rem = reinterpret_cast<int32_t*>(rng + 4);
    if (--(*rem) <= 0) {
        MtRefill(rng);
    }
    auto** nextPtr = reinterpret_cast<uint32_t**>(rng + 8);
    uint32_t y = *(*nextPtr)++;
    y ^= (y >> 11);
    y ^= ((y & 0xFF3A58ADu) << 7);
    y ^= ((y & 0xFFFFDF8Cu) << 15);
    y ^= (y >> 18);
    return y;
}

void __stdcall Hook_GameFlow_AssignStartPositions(uint8_t* gf) {
    if (!gf || !g_slotExpansionActive.load()) {
        if (g_orig_AssignStartPositions) {
            g_orig_AssignStartPositions(gf);
        }
        return;
    }
    auto** begin = *reinterpret_cast<uint8_t***>(gf + 0x9BC);
    auto** end   = *reinterpret_cast<uint8_t***>(gf + 0x9C0);
    const int n = (begin && end && end > begin) ? static_cast<int>(end - begin) : 0;
    if (n <= 8) {
        if (g_orig_AssignStartPositions) {
            g_orig_AssignStartPositions(gf);
        }
        return;
    }
    const int count = (n > 32) ? 32 : n;
    int pos[32];
    for (int i = 0; i < count; ++i) {
        pos[i] = i + 1;
    }
    const int32_t mode = *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode);
    uint8_t* sess = *reinterpret_cast<uint8_t**>(kAddr_SessionPtr);
    uint8_t* rng = (mode == 6 && sess) ? (sess + 0x80) : nullptr;
    uint32_t fallbackSeed = 0x12345678u;
    for (int i = count - 1; i > 0; --i) {
        uint32_t r = rng ? MtNext(rng) : (fallbackSeed = fallbackSeed * 1664525u + 1013904223u);
        int j = static_cast<int>(r % static_cast<uint32_t>(i + 1));
        if (j != i) {
            int tmp = pos[i];
            pos[i] = pos[j];
            pos[j] = tmp;
        }
    }
    for (int i = 0; i < count; ++i) {
        if (begin[i]) {
            *reinterpret_cast<int32_t*>(begin[i] + 0x370) = pos[i];
        }
    }
    LogInfo("[BOTS] AssignStartPositions16: assigned %d shuffled grid slots.", count);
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
    static const uint8_t sig_rp_disconnect[6]    = {0x57, 0x8B, 0xF8, 0xF6, 0x87, 0x74};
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
           CheckBytes(kAddr_ReplPlayer_DisconnectPeer, sig_rp_disconnect, sizeof(sig_rp_disconnect)) &&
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
    const int maxSlots = std::min(GetEffectiveMaxSlots(), std::max(2, maxPub + maxPriv));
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
    *reinterpret_cast<uint32_t*>(rs + kOff_RS_FilledPublicSlots + 0x0C) = static_cast<uint32_t>(newCount & 0x1F);
    *reinterpret_cast<uint8_t*>(rs + kOff_RS_FilledPublicSlots + 0x04) = 1;
    *reinterpret_cast<uint8_t*>(rs + kOff_RS_Dirty) = 1;

    int botCountNow = 0;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        g_bots.push_back(rp);
        botCountNow = static_cast<int>(g_bots.size());
    }
    SteamBridge::Instance().SetHostBotCount(botCountNow);

    const int idx1 = FindPlayerIndex1Based(rs, rp);
    const int regObjs = (beginPtr && endPtr >= beginPtr) ? static_cast<int>((endPtr + 1) - beginPtr) : -1;
    LogInfo("[BOTS] Added bot rp=%p netId=%u peerId=%u slot=%d (totalPlayers=%d regObjs=%d)",
            rp, static_cast<unsigned>(netId), hostPeerId, idx1, newCount, regObjs);
    return idx1;
}

std::atomic<bool> g_removingBot{false};
void(*g_orig_ReplPlayer_DisconnectPeer)() = nullptr;

bool __stdcall ShouldSkipPeerDisconnectForBot(void* rp) {
    if (g_removingBot.load()) {
        return true;
    }
    if (!rp) {
        return false;
    }
    const uint64_t uid = *reinterpret_cast<const uint64_t*>(static_cast<const uint8_t*>(rp) + kOff_RP_UId + 0x10);
    return (uid & 0xFFFFFFFFFFFF0000ULL) == 0x464F32424F540000ULL;
}

__declspec(naked) void Hook_ReplPlayer_DisconnectPeer() {
    __asm {
        push eax
        push ecx
        push edx
        push eax
        call ShouldSkipPeerDisconnectForBot
        test al, al
        pop edx
        pop ecx
        pop eax
        jnz skip_disconnect
        jmp dword ptr [g_orig_ReplPlayer_DisconnectPeer]
    skip_disconnect:
        ret
    }
}

bool RemoveBotPtrInternal(uint8_t* sess, void* rp) {
    if (!sess || !rp) {
        return false;
    }
    uint8_t* rs = GetReplicatedSession(sess);
    const bool stillInSession = (rs && FindPlayerIndex1Based(rs, rp) > 0);
    int botCountNow = 0;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        g_bots.erase(std::remove(g_bots.begin(), g_bots.end(), rp), g_bots.end());
        botCountNow = static_cast<int>(g_bots.size());
    }
    SteamBridge::Instance().SetHostBotCount(botCountNow);
    if (stillInSession) {
        auto delPlayer = reinterpret_cast<fn_Session_DeletePlayerByPtr_t>(kAddr_Session_DeletePlayerByPtr);
        g_removingBot.store(true);
        delPlayer(sess, rp);
        g_removingBot.store(false);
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
    SteamBridge::Instance().SetHostBotCount(0);
    if (!sess || toDelete.empty()) {
        return;
    }
    uint8_t* rs = GetReplicatedSession(sess);
    auto delPlayer = reinterpret_cast<fn_Session_DeletePlayerByPtr_t>(kAddr_Session_DeletePlayerByPtr);
    g_removingBot.store(true);
    for (auto it = toDelete.rbegin(); it != toDelete.rend(); ++it) {
        if (rs && FindPlayerIndex1Based(rs, *it) > 0) {
            delPlayer(sess, *it);
        }
    }
    g_removingBot.store(false);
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
    val = std::max(0, std::min(GetEffectiveMaxSlots() - 1, val));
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

int __cdecl Lua_FO2MP_Random(lua_State* L) {
    int maxVal = (LuaGetTop(L) >= 1) ? LuaToInteger(L, 1) : 1;
    if (maxVal < 1) maxVal = 1;
    static std::mt19937 rng(static_cast<uint32_t>(GetTickCount64() ^ GetCurrentProcessId()));
    std::uniform_int_distribution<int> dist(1, maxVal);
    LuaPushNumber(L, static_cast<float>(dist(rng)));
    return 1;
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
    int onRooms = 0, onPlayers = 0, lanRooms = 0, lanPlayers = 0;
    bool ready = false;
    SteamBridge::Instance().GetMenuOnlineStats(&onRooms, &onPlayers, &lanRooms, &lanPlayers, &ready);
    LuaPushNumber(L, static_cast<float>(ready ? onRooms : -1));
    LuaPushNumber(L, static_cast<float>(onPlayers));
    LuaPushNumber(L, static_cast<float>(ready ? lanRooms : -1));
    LuaPushNumber(L, static_cast<float>(lanPlayers));
    return 4;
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

int __cdecl Lua_FO2MP_PopJoinNotice(lua_State* L) {
    std::string msg = SteamBridge::Instance().PopJoinNotice();
    if (msg.empty()) {
        return 0;
    }
    reinterpret_cast<fn_lua_pushstring_t>(kAddr_lua_pushstring)(L, msg.c_str());
    return 1;
}

int __cdecl Lua_FO2MP_PopDisconnectReason(lua_State* L) {
    std::string msg = SteamBridge::Instance().PopDisconnectReason();
    if (msg.empty()) {
        return 0;
    }
    reinterpret_cast<fn_lua_pushstring_t>(kAddr_lua_pushstring)(L, msg.c_str());
    return 1;
}

int __cdecl Lua_FO2MP_GetExpectedHumanCount(lua_State* L) {
    LuaPushNumber(L, static_cast<float>(SteamBridge::Instance().GetExpectedHumanCount()));
    return 1;
}

std::string HostKickOrBanAtSlot(int idx1, bool doBan) {
    uint8_t* sess = GetSession();
    if (!IsHostActive(sess) || idx1 <= 1) {
        return {};
    }
    uint8_t* rs = GetReplicatedSession(sess);
    void* rp = GetSessionPlayerAt(rs, idx1 - 1);
    if (!rp) {
        return {};
    }
    bool isBot = false;
    {
        std::lock_guard<std::mutex> lock(g_botMutex);
        isBot = std::find(g_bots.begin(), g_bots.end(), rp) != g_bots.end();
    }
    if (isBot) {
        if (!doBan && RemoveBotPtrInternal(sess, rp)) {
            if (g_desiredBots > 0) --g_desiredBots;
            return "[FO2MP] Bot removed.";
        }
        return "[FO2MP] Cannot ban an AI bot.";
    }

    // Compute 1-based human ordinal among non-bot players (host = 1, first remote human = 2, ...)
    // rs[0] is host (idx1 = 1); target is rs[idx1 - 1], so count remote humans strictly before idx1 - 1.
    int humanOrd = 2;
    int total = GetSessionPlayersCount(rs);
    for (int i = 1; i < idx1 - 1 && i < total; ++i) {
        void* p = GetSessionPlayerAt(rs, i);
        bool pIsBot = false;
        {
            std::lock_guard<std::mutex> lock(g_botMutex);
            pIsBot = std::find(g_bots.begin(), g_bots.end(), p) != g_bots.end();
        }
        if (!pIsBot) {
            ++humanOrd;
        }
    }

    std::string targetName;
    uint64_t targetSid = 0;
    const std::string query = std::to_string(humanOrd);
    const bool netOk = doBan
        ? SteamBridge::Instance().BanPeerByNameOrSlot(query, &targetName, &targetSid)
        : SteamBridge::Instance().KickPeerByNameOrSlot(query, &targetName, &targetSid);

    // Do NOT call Session::DeletePlayerByPtr directly on remote human players:
    // erasing a client's own ReplicatedPlayer while still connected triggers R6025 purecall on the client.
    // Closing their P2P connection in SteamBridge disconnects them cleanly on both host and client.
    if (netOk) {
        if (doBan) {
            return "[FO2MP] Banned " + targetName + " (" + std::to_string(targetSid) + ")";
        }
        return "[FO2MP] Kicked " + targetName;
    }
    return doBan ? "[FO2MP] Could not find player SteamID to ban." : "[FO2MP] Could not find player to kick.";
}

int __cdecl Lua_FO2MP_HostKickPlayer(lua_State* L) {
    const int idx1 = (LuaGetTop(L) >= 1) ? LuaToInteger(L, 1) : 0;
    std::string msg = HostKickOrBanAtSlot(idx1, false);
    reinterpret_cast<fn_lua_pushstring_t>(kAddr_lua_pushstring)(L, msg.c_str());
    return 1;
}

int __cdecl Lua_FO2MP_HostBanPlayer(lua_State* L) {
    const int idx1 = (LuaGetTop(L) >= 1) ? LuaToInteger(L, 1) : 0;
    std::string msg = HostKickOrBanAtSlot(idx1, true);
    reinterpret_cast<fn_lua_pushstring_t>(kAddr_lua_pushstring)(L, msg.c_str());
    return 1;
}

int __cdecl Lua_FO2MP_HostChatCommand(lua_State* L) {
    const char* raw = (LuaGetTop(L) >= 1) ? LuaToString(L, 1) : nullptr;
    if (!raw || raw[0] != '/') {
        reinterpret_cast<fn_lua_pushstring_t>(kAddr_lua_pushstring)(L, "");
        return 1;
    }
    uint8_t* sess = GetSession();
    const bool isHost = IsHostActive(sess);

    std::string line(raw);
    size_t sp = line.find(' ');
    std::string cmd = (sp == std::string::npos) ? line : line.substr(0, sp);
    for (char& ch : cmd) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    std::string arg = (sp == std::string::npos) ? std::string() : line.substr(sp + 1);
    size_t as = arg.find_first_not_of(" \t");
    arg = (as == std::string::npos) ? std::string() : arg.substr(as);

    std::string reply;
    if (cmd == "/help") {
        reply = isHost
            ? "[FO2MP] /ping, /invite, /bots <N>, /skill <1-4>, /kick, /ban, /bans, /unban"
            : "[FO2MP] /ping, /invite, /help";
    } else if (cmd == "/ping") {
        auto players = SteamBridge::Instance().GetLobbyPlayersSnapshot();
        if (players.empty()) {
            int p = SteamBridge::Instance().GetCurrentLobbyPingMs();
            reply = (p >= 0) ? ("[FO2MP] Ping to host: " + std::to_string(p) + "ms") : "[FO2MP] Ping: N/A";
        } else {
            reply = "[FO2MP] Ping: ";
            size_t shown = 0;
            for (const auto& pl : players) {
                if (shown > 0) reply += ", ";
                reply += pl.name;
                if (pl.isSelf) {
                    reply += " (you)";
                } else if (pl.pingMs >= 0) {
                    reply += " " + std::to_string(pl.pingMs) + "ms";
                } else {
                    reply += " ...";
                }
                if (++shown >= 8) break;
            }
        }
    } else if (cmd == "/invite") {
        if (SteamBridge::Instance().OpenSteamInviteDialog()) {
            reply = "[FO2MP] Opened Steam invite overlay.";
        } else {
            reply = "[FO2MP] Steam lobby not ready for invites.";
        }
    } else if (!isHost) {
        reply = "[FO2MP] Host-only command. Try /ping, /invite, /help";
    } else if (cmd == "/bots") {
        if (arg.empty()) {
            std::lock_guard<std::mutex> lock(g_botMutex);
            reply = "[FO2MP] AI bots: " + std::to_string(g_desiredBots) + " (use /bots <0-14>)";
        } else {
            int val = std::atoi(arg.c_str());
            val = std::max(0, std::min(GetEffectiveMaxSlots() - 1, val));
            {
                std::lock_guard<std::mutex> lock(g_botMutex);
                g_desiredBots = val;
            }
            reply = "[FO2MP] AI bots set to " + std::to_string(val);
        }
    } else if (cmd == "/skill") {
        static const char* kSkillNames[] = {"", "EASY", "NORMAL", "HARD", "PRO"};
        if (arg.empty()) {
            int cur = std::max(1, std::min(4, g_desiredBotSkill));
            reply = std::string("[FO2MP] AI skill: ") + kSkillNames[cur] + " (use /skill easy|normal|hard|pro)";
        } else {
            std::string low = arg;
            for (char& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            int v = 0;
            if (low == "1" || low == "easy") v = 1;
            else if (low == "2" || low == "normal") v = 2;
            else if (low == "3" || low == "hard") v = 3;
            else if (low == "4" || low == "pro") v = 4;
            if (v >= 1 && v <= 4) {
                g_desiredBotSkill = v;
                reply = std::string("[FO2MP] AI skill set to ") + kSkillNames[v];
            } else {
                reply = "[FO2MP] Usage: /skill easy|normal|hard|pro (or 1-4)";
            }
        }
    } else if (cmd == "/bans") {
        auto bans = SteamBridge::Instance().GetBanListSnapshot();
        if (bans.empty()) {
            reply = "[FO2MP] Ban list is empty.";
        } else {
            reply = "[FO2MP] Banned (" + std::to_string(bans.size()) + "): ";
            for (size_t i = 0; i < bans.size() && i < 6; ++i) {
                if (i > 0) reply += ", ";
                reply += "#" + std::to_string(i + 1) + " " + bans[i].second;
            }
            if (bans.size() > 6) {
                reply += " ...";
            }
        }
    } else if (cmd == "/unban") {
        std::string removed;
        if (arg.empty()) {
            reply = "[FO2MP] Usage: /unban <# | name | all>";
        } else if (SteamBridge::Instance().UnbanByQuery(arg, &removed)) {
            reply = "[FO2MP] Unbanned " + removed;
        } else {
            reply = "[FO2MP] Not found in ban list.";
        }
    } else if (cmd == "/kick" || cmd == "/ban") {
        const bool doBan = (cmd == "/ban");
        if (arg.empty()) {
            reply = doBan ? "[FO2MP] Usage: /ban <name or slot#>" : "[FO2MP] Usage: /kick <name or slot#>";
        } else {
            bool allDigits = true;
            for (char c : arg) {
                if (!std::isdigit(static_cast<unsigned char>(c))) { allDigits = false; break; }
            }
            if (allDigits && arg.size() <= 2) {
                int slotNum = std::atoi(arg.c_str());
                reply = HostKickOrBanAtSlot(slotNum, doBan);
                if (reply.empty()) {
                    reply = "[FO2MP] Invalid slot number.";
                }
            } else {
                std::string name;
                uint64_t sid = 0;
                const bool ok = doBan
                    ? SteamBridge::Instance().BanPeerByNameOrSlot(arg, &name, &sid)
                    : SteamBridge::Instance().KickPeerByNameOrSlot(arg, &name, &sid);
                if (ok) {
                    reply = doBan
                        ? ("[FO2MP] Banned " + name + " (" + std::to_string(sid) + ")")
                        : ("[FO2MP] Kicked " + name);
                } else {
                    reply = "[FO2MP] Player not found.";
                }
            }
        }
    } else {
        reply = "[FO2MP] Unknown command. Type /help";
    }

    reinterpret_cast<fn_lua_pushstring_t>(kAddr_lua_pushstring)(L, reply.c_str());
    return 1;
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
    RegisterLuaFunction(L, "FO2MP_PopJoinNotice", &Lua_FO2MP_PopJoinNotice);
    RegisterLuaFunction(L, "FO2MP_PopDisconnectReason", &Lua_FO2MP_PopDisconnectReason);
    RegisterLuaFunction(L, "FO2MP_GetExpectedHumanCount", &Lua_FO2MP_GetExpectedHumanCount);
    RegisterLuaFunction(L, "FO2MP_HostKickPlayer", &Lua_FO2MP_HostKickPlayer);
    RegisterLuaFunction(L, "FO2MP_HostBanPlayer", &Lua_FO2MP_HostBanPlayer);
    RegisterLuaFunction(L, "FO2MP_HostChatCommand", &Lua_FO2MP_HostChatCommand);
    RegisterLuaFunction(L, "FO2MP_GetBotCount", &Lua_FO2MP_GetBotCount);
    RegisterLuaFunction(L, "FO2MP_AddBot", &Lua_FO2MP_AddBot);
    RegisterLuaFunction(L, "FO2MP_RemoveLastBot", &Lua_FO2MP_RemoveLastBot);
    RegisterLuaFunction(L, "FO2MP_RemoveBotAtIndex", &Lua_FO2MP_RemoveBotAtIndex);
    RegisterLuaFunction(L, "FO2MP_ClearAllBots", &Lua_FO2MP_ClearAllBots);
    RegisterLuaFunction(L, "FO2MP_IsBotIndex", &Lua_FO2MP_IsBotIndex);
    RegisterLuaFunction(L, "FO2MP_Random", &Lua_FO2MP_Random);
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

    ReplaceFirst(
        src,
        "{L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\", L\"8\"},\r\n\t\t{2, 3, 4, 5, 6, 7, 8},",
        "{L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\", L\"8\", L\"9\", L\"10\", L\"11\", L\"12\", L\"13\", L\"14\", L\"15\"},\r\n\t\t{2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},");

    ok &= ReplaceFirst(
        src,
        "local DerbyDamageLevel=10",
        "local DerbyDamageLevel=10\r\nlocal AIBots=8\r\nlocal AISkill=9");

    ok &= ReplaceFirst(
        src,
        "NumOptions = table.getn(OptionItems)",
        "table.insert(OptionItems, {\r\n"
        "\t\t\tL\"AI BOTS\",\r\n"
        "\t\t\t{L\"0\", L\"1\", L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\", L\"8\", L\"9\", L\"10\", L\"11\", L\"12\", L\"13\", L\"14\"},\r\n"
        "\t\t\t{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14},\r\n"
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
        "\t\tif curBots < 0 then curBots = 0 elseif curBots > 14 then curBots = 14 end\r\n"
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

    ReplaceFirst(
        src,
        "{L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\", L\"8\"},\r\n\t\t{2, 3, 4, 5, 6, 7, 8},",
        "{L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\", L\"8\", L\"9\", L\"10\", L\"11\", L\"12\", L\"13\", L\"14\", L\"15\"},\r\n\t\t{2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},");

    ok &= ReplaceFirst(
        src,
        "local DerbyDamageLevel=10",
        "local DerbyDamageLevel=10\r\nlocal AIBots=8\r\nlocal AISkill=9\r\nlocal RoomName=10");

    ok &= ReplaceFirst(
        src,
        "NumOptions = table.getn(OptionItems)",
        "table.insert(OptionItems, {\r\n"
        "\t\t\tL\"AI BOTS\",\r\n"
        "\t\t\t{L\"0\", L\"1\", L\"2\", L\"3\", L\"4\", L\"5\", L\"6\", L\"7\", L\"8\", L\"9\", L\"10\", L\"11\", L\"12\", L\"13\", L\"14\"},\r\n"
        "\t\t\t{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14},\r\n"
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
        "\t\ttable.insert(OptionItems, {\r\n"
        "\t\t\tL\"ROOM NAME\",\r\n"
        "\t\t\t{ (FO2MP_CustomRoomName and FO2MP_CustomRoomName ~= L\"\") and FO2MP_CustomRoomName or PlayerProfile:GetName() },\r\n"
        "\t\t\t{ 1 },\r\n"
        "\t\t\t1,\r\n"
        "\t\t\ttrue,\r\n"
        "\t\t\tnil,\r\n"
        "\t\t\tL\"Press Left/Right or Space to enter custom lobby name\"\r\n"
        "\t\t})\r\n"
        "\t\tRoomName = table.getn(OptionItems)\r\n"
        "\t\tNumOptions = table.getn(OptionItems)");

    ok &= ReplaceFirst(
        src,
        "Creating=false",
        "Creating=false\r\n"
        "\tif AIBots and OptionItems[AIBots] then\r\n"
        "\t\tlocal curBots = FO2MP_GetDesiredBots and FO2MP_GetDesiredBots() or 0\r\n"
        "\t\tif curBots < 0 then curBots = 0 elseif curBots > 14 then curBots = 14 end\r\n"
        "\t\tSetSelectedItem(AIBots, curBots + 1)\r\n"
        "\t\tSetEnabled(AIBots, true)\r\n"
        "\tend\r\n"
        "\tif AISkill and OptionItems[AISkill] then\r\n"
        "\t\tlocal curSkill = FO2MP_GetBotSkill and FO2MP_GetBotSkill() or 2\r\n"
        "\t\tif curSkill < 1 then curSkill = 1 elseif curSkill > 4 then curSkill = 4 end\r\n"
        "\t\tSetSelectedItem(AISkill, curSkill)\r\n"
        "\t\tSetEnabled(AISkill, true)\r\n"
        "\tend\r\n"
        "\tif RoomName and OptionItems[RoomName] then\r\n"
        "\t\tOptionItems[RoomName][ItemLabels][1] = (FO2MP_CustomRoomName and FO2MP_CustomRoomName ~= L\"\") and FO2MP_CustomRoomName or PlayerProfile:GetName()\r\n"
        "\t\tSetSelectedItem(RoomName, 1)\r\n"
        "\t\tSetEnabled(RoomName, true)\r\n"
        "\tend");

    ok &= ReplaceFirst(
        src,
        "local handler = InputHandler { Name=\"inputhandler\" }",
        "local function FO2MP_OpenRoomNameEditor(menuHandler)\r\n"
        "\t\tlocal oldBox = wm.GetWindow(\"fo2mp_roomname_box\")\r\n"
        "\t\tif oldBox then wm.DeactivateWindow(oldBox) end\r\n"
        "\t\tlocal oldBg = wm.GetWindow(\"fo2mp_roomname_bg\")\r\n"
        "\t\tif oldBg then wm.DeactivateWindow(oldBg) end\r\n"
        "\t\tlocal ol = wm.GetWindow(\"optionlist\")\r\n"
        "\t\tlocal la = wm.GetWindow(\"leftarrow\")\r\n"
        "\t\tlocal ra = wm.GetWindow(\"rightarrow\")\r\n"
        "\t\tif ol then ol:HideWindow() end\r\n"
        "\t\tif la then la:HideWindow() end\r\n"
        "\t\tif ra then ra:HideWindow() end\r\n"
        "\t\tlocal bg = Frame { Name=\"fo2mp_roomname_bg\", Position=POS(0,0), Size=SIZE(640,480), Color={0,0,0,0.75*MAX_VERTEXCOLOR_A}, DrawBackgroundColor=TRUE }\r\n"
        "\t\twm.ActivateWindow(bg)\r\n"
        "\t\tlocal box = Frame { Name=\"fo2mp_roomname_box\", Position=POS(145,180), Size=SIZE(350,112), Color={12,12,12,0.95*MAX_VERTEXCOLOR_A}, DrawBackgroundColor=TRUE, ShowBorders=TRUE }\r\n"
        "\t\tStaticText { Title=L\"ENTER ROOM NAME\", Position=POS(20,14), Size=SIZE(310,18), Font=fontmedium(), Color=GetPaletteColor(33), Parent=box }\r\n"
        "\t\tlocal ed = EditText { Name=\"fo2mp_roomname_ed\", Position=POS(20,46), Size=SIZE(310,20), Font=fontmedium(), Color=GetPaletteColor(34), Parent=box }\r\n"
        "\t\tStaticText { Title=L\"ENTER: SAVE    ESC: CANCEL\", Position=POS(20,82), Size=SIZE(310,14), Font=fontsmall(), Color={190,190,190,255}, Parent=box }\r\n"
        "\t\ted:SetTextBufferSize(24)\r\n"
        "\t\twm.ActivateWindow(box)\r\n"
        "\t\ted:ShowWindow()\r\n"
        "\t\tlocal function closeEditor()\r\n"
        "\t\t\ted:ResetTextBuffer()\r\n"
        "\t\t\ted:HideWindow()\r\n"
        "\t\t\twm.DeactivateWindow(box)\r\n"
        "\t\t\twm.DeactivateWindow(bg)\r\n"
        "\t\t\tif ol then ol:ShowWindow() end\r\n"
        "\t\t\tif la then la:ShowWindow() end\r\n"
        "\t\t\tif ra then ra:ShowWindow() end\r\n"
        "\t\t\tmenuHandler:SetFocus()\r\n"
        "\t\tend\r\n"
        "\t\ted.onEsc = function()\r\n"
        "\t\t\tcloseEditor()\r\n"
        "\t\tend\r\n"
        "\t\ted.onTextEntered = function()\r\n"
        "\t\t\tlocal txt = ed:GetTextBufferUnicode()\r\n"
        "\t\t\tif txt and txt ~= L\"\" then\r\n"
        "\t\t\t\tFO2MP_CustomRoomName = txt\r\n"
        "\t\t\telse\r\n"
        "\t\t\t\tFO2MP_CustomRoomName = nil\r\n"
        "\t\t\tend\r\n"
        "\t\t\tif RoomName and OptionItems[RoomName] then\r\n"
        "\t\t\t\tOptionItems[RoomName][ItemLabels][1] = (FO2MP_CustomRoomName and FO2MP_CustomRoomName ~= L\"\") and FO2MP_CustomRoomName or PlayerProfile:GetName()\r\n"
        "\t\t\t\toptionlist:Refresh()\r\n"
        "\t\t\t\tUpdateArrows(self)\r\n"
        "\t\t\tend\r\n"
        "\t\t\tcloseEditor()\r\n"
        "\t\tend\r\n"
        "\t\ted:SetFocus()\r\n"
        "\tend\r\n"
        "\tlocal handler = InputHandler { Name=\"inputhandler\" }");

    ok &= ReplaceFirst(
        src,
        "elseif VirtualKey == KeyCodes[\"BUTTON_LEFT\"] then",
        "elseif selectedRow == RoomName and (VirtualKey == KeyCodes[\"BUTTON_LEFT\"] or VirtualKey == KeyCodes[\"BUTTON_RIGHT\"] or Character == 32) then\r\n"
        "\t\t\tFO2MP_OpenRoomNameEditor(handler)\r\n"
        "\t\t\tplaymenusound_action()\r\n"
        "\t\telseif VirtualKey == KeyCodes[\"BUTTON_LEFT\"] then");

    ok &= ReplaceFirst(
        src,
        "info.SessionName = PlayerProfile:GetName()",
        "info.SessionName = (FO2MP_CustomRoomName and FO2MP_CustomRoomName ~= L\"\") and FO2MP_CustomRoomName or PlayerProfile:GetName()");

    ok &= ReplaceFirst(
        src,
        "info.SessionName = PlayerProfile:GetName()",
        "info.SessionName = (FO2MP_CustomRoomName and FO2MP_CustomRoomName ~= L\"\") and FO2MP_CustomRoomName or PlayerProfile:GetName()");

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

    ok &= ReplaceFirst(
        src,
        "function menu_multiplayer_creategame.update(self, time)\r\n\tself.parent:update(self, time)",
        "function menu_multiplayer_creategame.update(self, time)\r\n"
        "\tself.parent:update(self, time)\r\n"
        "\tlocal _rnEd = wm.GetWindow(\"fo2mp_roomname_ed\")\r\n"
        "\tif _rnEd then _rnEd:ProcessKeyQueue() end");

    return ok;
}

bool PatchMainMenuOnlineCounter(std::string& src) {
    bool ok = true;

    ok &= ReplaceFirst(
        src,
        "function menu_mainmenu.init(self)\r\n\tself.parent:init(self)",
        "function menu_mainmenu.init(self)\r\n\tself.parent:init(self)\r\n"
        "\tself._fo2mp_status_text = nil\r\n"
        "\tself._fo2mp_lan_text = nil\r\n"
        "\tself._fo2mp_next_check = 0\r\n"
        "\tself._fo2mp_status_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_online_status\",\r\n"
        "\t\tTitle=ConvertToWString(\"ONLINE ROOMS: ...\"),\r\n"
        "\t\tPosition=SAFEPOS(16, 68),\r\n"
        "\t\tSize=SIZE(360, 24),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontmedium(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}\r\n"
        "\tself._fo2mp_lan_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_lan_status\",\r\n"
        "\t\tTitle=ConvertToWString(\"LAN ROOMS: ...\"),\r\n"
        "\t\tPosition=SAFEPOS(16, 88),\r\n"
        "\t\tSize=SIZE(360, 24),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontmedium(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}\r\n"
        "\tself._fo2mp_update_text = \"\"\r\n"
        "\tself._fo2mp_update_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_update_status\",\r\n"
        "\t\tTitle=L\"\",\r\n"
        "\t\tPosition=SAFEPOS(16, 110),\r\n"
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
        "\t\tlocal onRooms, onPlayers, lanRooms, lanPlayers = FO2MP_GetOnlineStats()\r\n"
        "\t\tlocal txt = \"ONLINE ROOMS: ...\"\r\n"
        "\t\tif onRooms and onRooms >= 0 then\r\n"
        "\t\t\tif onRooms > 0 then\r\n"
        "\t\t\t\ttxt = string.format(\"ONLINE ROOMS: %d (%d)\", onRooms, onPlayers or 0)\r\n"
        "\t\t\telse\r\n"
        "\t\t\t\ttxt = \"ONLINE ROOMS: 0\"\r\n"
        "\t\t\tend\r\n"
        "\t\tend\r\n"
        "\t\tif txt ~= self._fo2mp_status_text then\r\n"
        "\t\t\tself._fo2mp_status_text = txt\r\n"
        "\t\t\tself._fo2mp_status_win:SetTitle(ConvertToWString(txt))\r\n"
        "\t\tend\r\n"
        "\t\tif self._fo2mp_lan_win then\r\n"
        "\t\t\tlocal ltxt = \"LAN ROOMS: ...\"\r\n"
        "\t\t\tif lanRooms and lanRooms >= 0 then\r\n"
        "\t\t\t\tif lanRooms > 0 then\r\n"
        "\t\t\t\t\tltxt = string.format(\"LAN ROOMS: %d (%d)\", lanRooms, lanPlayers or 0)\r\n"
        "\t\t\t\telse\r\n"
        "\t\t\t\t\tltxt = \"LAN ROOMS: 0\"\r\n"
        "\t\t\t\tend\r\n"
        "\t\t\tend\r\n"
        "\t\t\tif ltxt ~= self._fo2mp_lan_text then\r\n"
        "\t\t\t\tself._fo2mp_lan_text = ltxt\r\n"
        "\t\t\t\tself._fo2mp_lan_win:SetTitle(ConvertToWString(ltxt))\r\n"
        "\t\t\tend\r\n"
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
        "function menu_mainmenu.deinit(self)\r\n\tself._fo2mp_status_win = nil\r\n\tself._fo2mp_status_text = nil\r\n\tself._fo2mp_lan_win = nil\r\n\tself._fo2mp_lan_text = nil\r\n\tself._fo2mp_update_win = nil\r\n\tself._fo2mp_update_text = nil\r\n\tself.parent:deinit(self)");

    return ok;
}

bool PatchMultiplayerMenuOnlineCounter(std::string& src) {
    bool ok = true;

    ok &= ReplaceFirst(
        src,
        "function menu_multiplayer.init(self) \r\n\tself.parent:init(self)",
        "function menu_multiplayer.init(self)\r\n\tself.parent:init(self)\r\n"
        "\tself._fo2mp_status_text = nil\r\n"
        "\tself._fo2mp_lan_text = nil\r\n"
        "\tself._fo2mp_next_check = 0\r\n"
        "\tself._fo2mp_status_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_online_status\",\r\n"
        "\t\tTitle=ConvertToWString(\"ONLINE ROOMS: ...\"),\r\n"
        "\t\tPosition=SAFEPOS(16, 68),\r\n"
        "\t\tSize=SIZE(360, 24),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontmedium(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}\r\n"
        "\tself._fo2mp_lan_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_lan_status\",\r\n"
        "\t\tTitle=ConvertToWString(\"LAN ROOMS: ...\"),\r\n"
        "\t\tPosition=SAFEPOS(16, 88),\r\n"
        "\t\tSize=SIZE(360, 24),\r\n"
        "\t\tLayer=6,\r\n"
        "\t\tFont=fontmedium(),\r\n"
        "\t\tColor=GetPaletteColor(34)\r\n"
        "\t}\r\n"
        "\tself._fo2mp_update_text = \"\"\r\n"
        "\tself._fo2mp_update_win = StaticText{\r\n"
        "\t\tName=\"fo2mp_update_status\",\r\n"
        "\t\tTitle=L\"\",\r\n"
        "\t\tPosition=SAFEPOS(16, 110),\r\n"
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
        "\tif FO2MP_PopDisconnectReason then\r\n"
        "\t\tlocal _dr = FO2MP_PopDisconnectReason()\r\n"
        "\t\tif _dr and _dr ~= \"\" then\r\n"
        "\t\t\tMessageBox(ConvertToWString(_dr), MESSAGEBOX_OK, function() end)\r\n"
        "\t\tend\r\n"
        "\tend\r\n"
        "\tif self._fo2mp_status_win and FO2MP_GetOnlineStats and (not self._fo2mp_next_check or time >= self._fo2mp_next_check) then\r\n"
        "\t\tself._fo2mp_next_check = time + 0.5\r\n"
        "\t\tlocal onRooms, onPlayers, lanRooms, lanPlayers = FO2MP_GetOnlineStats()\r\n"
        "\t\tlocal txt = \"ONLINE ROOMS: ...\"\r\n"
        "\t\tif onRooms and onRooms >= 0 then\r\n"
        "\t\t\tif onRooms > 0 then\r\n"
        "\t\t\t\ttxt = string.format(\"ONLINE ROOMS: %d (%d)\", onRooms, onPlayers or 0)\r\n"
        "\t\t\telse\r\n"
        "\t\t\t\ttxt = \"ONLINE ROOMS: 0\"\r\n"
        "\t\t\tend\r\n"
        "\t\tend\r\n"
        "\t\tif txt ~= self._fo2mp_status_text then\r\n"
        "\t\t\tself._fo2mp_status_text = txt\r\n"
        "\t\t\tself._fo2mp_status_win:SetTitle(ConvertToWString(txt))\r\n"
        "\t\tend\r\n"
        "\t\tif self._fo2mp_lan_win then\r\n"
        "\t\t\tlocal ltxt = \"LAN ROOMS: ...\"\r\n"
        "\t\t\tif lanRooms and lanRooms >= 0 then\r\n"
        "\t\t\t\tif lanRooms > 0 then\r\n"
        "\t\t\t\t\tltxt = string.format(\"LAN ROOMS: %d (%d)\", lanRooms, lanPlayers or 0)\r\n"
        "\t\t\t\telse\r\n"
        "\t\t\t\t\tltxt = \"LAN ROOMS: 0\"\r\n"
        "\t\t\t\tend\r\n"
        "\t\t\tend\r\n"
        "\t\t\tif ltxt ~= self._fo2mp_lan_text then\r\n"
        "\t\t\t\tself._fo2mp_lan_text = ltxt\r\n"
        "\t\t\t\tself._fo2mp_lan_win:SetTitle(ConvertToWString(ltxt))\r\n"
        "\t\t\tend\r\n"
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

bool PatchStartpointsBed(std::string& src) {
    // Pure Lua 5.0 (no math/table libs required): synthesize Startpoints[9..16] behind [1..8]
    // Works for both Race grids (4 rows of 2 shifted back by 4*rowStep) and Derby rings (outer ring -7.5m).
    src.append(
        "\r\n-- FO2MP: extend 8-car startpoints to 16 slots\r\n"
        "if Startpoints and Count and Count >= 8 and Count < 16 then\r\n"
        "\tlocal baseCount = Count\r\n"
        "\tlocal p1 = Startpoints[1] and Startpoints[1].Position\r\n"
        "\tlocal p7 = Startpoints[7] and Startpoints[7].Position\r\n"
        "\tlocal z1 = Startpoints[1] and Startpoints[1].Orientation and Startpoints[1].Orientation.z\r\n"
        "\tlocal isGrid = false\r\n"
        "\tlocal gridDx, gridDy, gridDz = 0, 0, 0\r\n"
        "\tif p1 and p7 and z1 then\r\n"
        "\t\tlocal dx = (p7[1] or 0) - (p1[1] or 0)\r\n"
        "\t\tlocal dy = (p7[2] or 0) - (p1[2] or 0)\r\n"
        "\t\tlocal dz = (p7[3] or 0) - (p1[3] or 0)\r\n"
        "\t\tlocal backDist = -(dx * (z1[1] or 0) + dy * (z1[2] or 0) + dz * (z1[3] or 0))\r\n"
        "\t\tif backDist > 8.0 then\r\n"
        "\t\t\tisGrid = true\r\n"
        "\t\t\tgridDx = dx * 1.34\r\n"
        "\t\t\tgridDy = dy * 1.34\r\n"
        "\t\t\tgridDz = dz * 1.34\r\n"
        "\t\tend\r\n"
        "\tend\r\n"
        "\tfor i = baseCount + 1, 16 do\r\n"
        "\t\tlocal srcIdx = i - baseCount\r\n"
        "\t\tlocal src = Startpoints[srcIdx]\r\n"
        "\t\tif src and src.Position and src.Orientation and src.Orientation.x and src.Orientation.y and src.Orientation.z then\r\n"
        "\t\t\tlocal ox, oy, oz = 0, 0, 0\r\n"
        "\t\t\tif isGrid then\r\n"
        "\t\t\t\tox, oy, oz = gridDx, gridDy + 0.15, gridDz\r\n"
        "\t\t\telse\r\n"
        "\t\t\t\tlocal fx = src.Orientation.z[1] or 0\r\n"
        "\t\t\t\tlocal fy = src.Orientation.z[2] or 0\r\n"
        "\t\t\t\tlocal fz = src.Orientation.z[3] or 1\r\n"
        "\t\t\t\tox, oy, oz = -fx * 7.5, -fy * 7.5 + 0.15, -fz * 7.5\r\n"
        "\t\t\tend\r\n"
        "\t\t\tStartpoints[i] = {\r\n"
        "\t\t\t\tPosition = {\r\n"
        "\t\t\t\t\t(src.Position[1] or 0) + ox,\r\n"
        "\t\t\t\t\t(src.Position[2] or 0) + oy,\r\n"
        "\t\t\t\t\t(src.Position[3] or 0) + oz,\r\n"
        "\t\t\t\t},\r\n"
        "\t\t\t\tOrientation = {\r\n"
        "\t\t\t\t\tx = { src.Orientation.x[1], src.Orientation.x[2], src.Orientation.x[3] },\r\n"
        "\t\t\t\t\ty = { src.Orientation.y[1], src.Orientation.y[2], src.Orientation.y[3] },\r\n"
        "\t\t\t\t\tz = { src.Orientation.z[1], src.Orientation.z[2], src.Orientation.z[3] },\r\n"
        "\t\t\t\t},\r\n"
        "\t\t\t}\r\n"
        "\t\t\tCount = i\r\n"
        "\t\tend\r\n"
        "\tend\r\n"
        "end\r\n");
    return true;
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
	{ name = L"Jack [BOT]",     gender = 0 },
	{ name = L"Sofia [BOT]",    gender = 1 },
	{ name = L"Frank [BOT]",    gender = 0 },
	{ name = L"Katie [BOT]",    gender = 1 },
	{ name = L"Jason [BOT]",    gender = 0 },
	{ name = L"Sally [BOT]",    gender = 1 },
	{ name = L"Ray [BOT]",      gender = 0 },
	{ name = L"Curtis [BOT]",   gender = 0 },
	{ name = L"Lei [BOT]",      gender = 1 },
	{ name = L"Lewis [BOT]",    gender = 0 },
	{ name = L"Jill [BOT]",     gender = 1 },
	{ name = L"Paul [BOT]",     gender = 0 },
	{ name = L"Vladimir [BOT]", gender = 0 },
	{ name = L"Anna [BOT]",     gender = 1 },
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

	local expectedHumans = humanCount
	if FO2MP_GetExpectedHumanCount then
		local eh = FO2MP_GetExpectedHumanCount()
		if eh and eh > expectedHumans then
			expectedHumans = eh
		end
	end

	local maxSlots = info.MaxPublicSlots + info.MaxPrivateSlots
	if maxSlots > 15 then maxSlots = 15 end
	if maxSlots < 2 then maxSlots = 2 end

	local maxBotsAllowed = maxSlots - expectedHumans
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
		if changedCount and wm and wm.GetWindow then
			local _lb = wm.GetWindow("list")
			if _lb then _lb:SetNumRows(Session:GetNumPlayers()) end
		end
		return
	end

	if changedCount and wm and wm.GetWindow then
		local _lb = wm.GetWindow("list")
		if _lb then _lb:SetNumRows(Session:GetNumPlayers()) end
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
	if poolSize > 1 and FO2MP_Random then
		for idx = poolSize, 2, -1 do
			local j = FO2MP_Random(idx)
			carPool[idx], carPool[j] = carPool[j], carPool[idx]
		end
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

    // 2. Host clicking Kick immediately removes bots or kicks human players (no vote delay)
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
        "\tend\r\n"
        "\tif Session:IsHost() and playerNum ~= 1 and FO2MP_HostKickPlayer then\r\n"
        "\t\tlocal _km = FO2MP_HostKickPlayer(playerNum)\r\n"
        "\t\tif _km and _km ~= \"\" then\r\n"
        "\t\t\tlocal _tc = Session:GetTextChat()\r\n"
        "\t\t\tlocal _lp = Session:GetLocalPlayer(1)\r\n"
        "\t\t\tif _tc and _lp then _tc:AddLocalLine(L(_km), _lp.UId) end\r\n"
        "\t\tend\r\n"
        "\t\tMode = LOBBY\r\n"
        "\t\tBuildLobbyMenuButtons()\r\n"
        "\t\treturn\r\n"
        "\tend");

    // 2c. Add BAN PLAYER button for host on remote human players in Player Details
    ok &= ReplaceFirst(
        src,
        "table.insert(menu_multiplayer_lobby.items, { ICON_MULTIPLAYER_PLAYER_KICK, function() StartKickVote(playerNum) end, ICON(menu_multiplayer_lobby, \"icon_kick_player\") } )",
        "table.insert(menu_multiplayer_lobby.items, { ICON_MULTIPLAYER_PLAYER_KICK, function() StartKickVote(playerNum) end, ICON(menu_multiplayer_lobby, \"icon_kick_player\") } )\r\n"
        "\t\tif Session:IsHost() and playerNum ~= 1 and FO2MP_HostBanPlayer and (not FO2MP_IsBotIndex or not FO2MP_IsBotIndex(playerNum)) then\r\n"
        "\t\t\ttable.insert(menu_multiplayer_lobby.items, { L\"BAN PLAYER\", function()\r\n"
        "\t\t\t\tlocal _bm = FO2MP_HostBanPlayer(playerNum)\r\n"
        "\t\t\t\tif _bm and _bm ~= \"\" then\r\n"
        "\t\t\t\t\tlocal _tc = Session:GetTextChat()\r\n"
        "\t\t\t\t\tlocal _lp = Session:GetLocalPlayer(1)\r\n"
        "\t\t\t\t\tif _tc and _lp then _tc:AddLocalLine(L(_bm), _lp.UId) end\r\n"
        "\t\t\t\tend\r\n"
        "\t\t\t\tMode = LOBBY\r\n"
        "\t\t\t\tBuildLobbyMenuButtons()\r\n"
        "\t\t\tend, ICON(menu_multiplayer_lobby, \"icon_kick_player\") } )\r\n"
        "\t\tend");

    // 2d. Intercept slash commands (/ping, /invite, /bots, /skill, /kick, /ban, /bans, /unban, /help) in lobby chat
    ok &= ReplaceFirst(
        src,
        "Session:GetTextChat():AddLocalLine(texteditor:GetTextBufferUnicode(), Session:GetLocalPlayer(1).UId)",
        "local _cmdReply = FO2MP_HostChatCommand and FO2MP_HostChatCommand(texteditor:GetTextBuffer()) or \"\"\r\n"
        "\t\t\tif _cmdReply and _cmdReply ~= \"\" then\r\n"
        "\t\t\t\tSession:GetTextChat():AddLocalLine(L(_cmdReply), Session:GetLocalPlayer(1).UId)\r\n"
        "\t\t\telse\r\n"
        "\t\t\t\tSession:GetTextChat():AddLocalLine(texteditor:GetTextBufferUnicode(), Session:GetLocalPlayer(1).UId)\r\n"
        "\t\t\tend");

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
    ReplaceFirst(
        src,
        "if not SessionError and (Session:GetProgress() == \"FAILED\" or Session:GetProgress() == \"NET_ERROR\") then",
        "if not SessionError and FO2MP_PopDisconnectReason then\r\n"
        "\t\tlocal _dr = FO2MP_PopDisconnectReason()\r\n"
        "\t\tif _dr and _dr ~= \"\" then\r\n"
        "\t\t\tSessionError = true\r\n"
        "\t\t\tMessageBox(ConvertToWString(_dr), MESSAGEBOX_OK, function() ExitLobby() end)\r\n"
        "\t\tend\r\n"
        "\tend\r\n\r\n"
        "\tif not SessionError and (Session:GetProgress() == \"FAILED\" or Session:GetProgress() == \"NET_ERROR\") then");

    // 5b. Guard list.onNeedData against stale row index > Session:GetNumPlayers() (prevents crash on bot removal)
    ReplaceFirst(
        src,
        "local player=Session:GetPlayer(RowNr)",
        "if RowNr < 1 or RowNr > Session:GetNumPlayers() then return end\r\n\t\tlocal player=Session:GetPlayer(RowNr)");

    // 5c. Run FO2MP_SyncBotsInLobby BEFORE SetNumRows(numplayers) so list never renders a removed bot row
    ok &= ReplaceFirst(
        src,
        "local numplayers = Session:GetNumPlayers()\r\n\tSetNumRows(numplayers)",
        "if FO2MP_SyncBotsInLobby then FO2MP_SyncBotsInLobby(false) end\r\n"
        "\tlocal numplayers = Session:GetNumPlayers()\r\n"
        "\tSetNumRows(numplayers)");

    ok &= ReplaceFirst(
        src,
        "local sessionchanged = Session:HasSessionChanged()",
        "if FO2MP_PopJoinNotice and Session and Session:IsHost() then\r\n"
        "\t\tlocal _jn = FO2MP_PopJoinNotice()\r\n"
        "\t\tif _jn and _jn ~= \"\" then\r\n"
        "\t\t\tlocal _tc = Session:GetTextChat()\r\n"
        "\t\t\tlocal _lp = Session:GetLocalPlayer(1)\r\n"
        "\t\t\tif _tc and _lp then _tc:AddLocalLine(L(_jn), _lp.UId) end\r\n"
        "\t\tend\r\n"
        "\tend\r\n"
        "\tlocal sessionchanged = Session:HasSessionChanged()");

    // 6. Expand lobby player list UI to show up to 15 slots when room has >8 slots
    if (g_slotExpansionActive.load()) {
        ok &= ReplaceFirst(
            src,
            "totalrows = 8",
            "totalrows = FO2MP_LobbyMaxRows or 8");

        ok &= ReplaceFirst(
            src,
            "wm.GetWindow(\"rowbg_row\"..i):SetColor(c, false)",
            "local rbg = wm.GetWindow(\"rowbg_row\"..i)\r\n\t\tif rbg then rbg:SetColor(c, false) end");

        ok &= ReplaceFirst(
            src,
            "\tlocal maxpl\r\n\tif PS2 then\r\n\t\tmaxpl = 6\r\n\telse\r\n\t\tmaxpl = 8\r\n\tend",
            "\tlocal maxpl = 8\r\n"
            "\tif PS2 then\r\n"
            "\t\tmaxpl = 6\r\n"
            "\telseif Session then\r\n"
            "\t\tlocal si = Session:GetInfo()\r\n"
            "\t\tif si then\r\n"
            "\t\t\tlocal total = (si.MaxPublicSlots or 0) + (si.MaxPrivateSlots or 0)\r\n"
            "\t\t\tif total > 8 then\r\n"
            "\t\t\t\tmaxpl = math.min(15, total)\r\n"
            "\t\t\tend\r\n"
            "\t\tend\r\n"
            "\tend\r\n"
            "\tFO2MP_LobbyMaxRows = maxpl\r\n"
            "\tif maxpl > 8 then\r\n"
            "\t\tLayout.ListTop = 148\r\n"
            "\t\tLayout.RowHeight = 11\r\n"
            "\t\tLayout.RowPadding = 1\r\n"
            "\t\tLayout.ReadyCenterY = 5.5\r\n"
            "\t\tLayout.VoiceCenterY = 5.5\r\n"
            "\t\tLayout.UpgradesTop = 1\r\n"
            "\t\tLayout.ListFont = fontsmall()\r\n"
            "\t\tLayout.ListFontScale = 0.72\r\n"
            "\t\tLayout.UpgradesScale = 0.72\r\n"
            "\t\tlocal msgWin = wm.GetWindow(\"msg\")\r\n"
            "\t\tif msgWin then msgWin:SetPosition(320, 330); msgWin:SetSize(640, 22) end\r\n"
            "\telse\r\n"
            "\t\tLayout.ListTop = 151\r\n"
            "\t\tLayout.RowHeight = 18\r\n"
            "\t\tLayout.RowPadding = 2\r\n"
            "\t\tLayout.ReadyCenterY = 9\r\n"
            "\t\tLayout.VoiceCenterY = 9\r\n"
            "\t\tLayout.UpgradesTop = 2\r\n"
            "\t\tLayout.ListFont = fontmedium()\r\n"
            "\t\tLayout.ListFontScale = 1.0\r\n"
            "\t\tLayout.UpgradesScale = 1.0\r\n"
            "\tend");

        ok &= ReplaceFirst(
            src,
            "local upgradebgsize = wm.GetResourceSize(\"upgrade_backdrop\")\r\n\tlocal upgradefullsize = wm.GetResourceSize(\"upgrade_glow_full\")",
            "local upgradebgsize = wm.GetResourceSize(\"upgrade_backdrop\")\r\n"
            "\tlocal upgradefullsize = wm.GetResourceSize(\"upgrade_glow_full\")\r\n"
            "\tlocal usc = Layout.UpgradesScale or 1.0\r\n"
            "\tupgradebgsize = { upgradebgsize[1] * usc, upgradebgsize[2] * usc }\r\n"
            "\tupgradefullsize = { upgradefullsize[1] * usc, upgradefullsize[2] * usc }");

        ok &= ReplaceFirst(
            src,
            "Font=Layout.ListFont, Layer=2",
            "Font=Layout.ListFont, FontScale=Layout.ListFontScale, Layer=2");

        ok &= ReplaceFirst(
            src,
            "Font=Layout.ListFont, Align=FONTF_CENTER, Layer=2",
            "Font=Layout.ListFont, FontScale=Layout.ListFontScale, Align=FONTF_CENTER, Layer=2");

        ok &= ReplaceFirst(
            src,
            "Size=wm.GetResourceSize(\"upgrade_glow_full\"), Layer=2",
            "Size=upgradefullsize, Layer=2");

        ok &= ReplaceFirst(
            src,
            "Font=Layout.ListFont, Align=FONTF_CENTER, Layer=2",
            "Font=Layout.ListFont, FontScale=Layout.ListFontScale, Align=FONTF_CENTER, Layer=2");

        ok &= ReplaceFirst(
            src,
            "Font=Layout.RankFont, Align=FONTF_CENTER, Layer=2",
            "Font=Layout.RankFont, FontScale=Layout.ListFontScale, Align=FONTF_CENTER, Layer=2");

        ok &= ReplaceFirst(
            src,
            "NumRows=8,",
            "NumRows=maxpl,");

        ok &= ReplaceFirst(
            src,
            "ready:SetPosition(Layout.ReadyCenterX - iconsize[1] / 2, Layout.ReadyCenterY - iconsize[2] / 2)\r\n\t\t\t\tready:SetSize(iconsize[1], iconsize[2])",
            "local rsc = (FO2MP_LobbyMaxRows and FO2MP_LobbyMaxRows > 8) and 0.72 or 1.0\r\n"
            "\t\t\t\tlocal rw, rh = iconsize[1] * rsc, iconsize[2] * rsc\r\n"
            "\t\t\t\tready:SetPosition(Layout.ReadyCenterX - rw / 2, Layout.ReadyCenterY - rh / 2)\r\n"
            "\t\t\t\tready:SetSize(rw, rh)");

        ok &= ReplaceFirst(
            src,
            "for i=1, 8 do",
            "for i=1, (FO2MP_LobbyMaxRows or 8) do");
    }

    return ok;
}

bool PatchTemplatesBed(std::string& src) {
    // Always hide the legacy GameSpy/OpenSpy logo (keeping the window alive for
    // OptionsPopup's multiplayer menu detection) and render a native Steam Relay
    // badge in its exact position when in Online mode.
    return ReplaceFirst(
        src,
        "if XBOX or MultiplayerMode == MPMODE_LAN then",
        "local _fo2gs = wm.GetWindow(\"menubar_gamespy_logo\")\r\n"
        "\tif _fo2gs then\r\n"
        "\t\t_fo2gs:HideWindow()\r\n"
        "\t\tif not XBOX and MultiplayerMode ~= MPMODE_LAN then\r\n"
        "\t\t\tlocal _lx, _ly = _fo2gs:GetPosition()\r\n"
        "\t\t\tlocal _lw, _lh = _fo2gs:GetSize()\r\n"
        "\t\t\tlocal _cx = (_lx or 480) + (_lw or 140) * 0.5\r\n"
        "\t\t\tlocal _cy = (_ly or 36)\r\n"
        "\t\t\tStaticText{Name=\"fo2mp_badge_top\",Title=L\"POWERED BY\",IgnoreGlobalAlpha=TRUE,Layer=5,Parent=p,Position=POS(_cx,_cy-6),Size=SIZE(200,14),Font=fontsmall(),Align=FONTF_CENTER,Color={215,215,215,235}}\r\n"
        "\t\t\tStaticText{Name=\"fo2mp_badge_main\",Title=L\"STEAM RELAY\",IgnoreGlobalAlpha=TRUE,Layer=5,Parent=p,Position=POS(_cx,_cy+7),Size=SIZE(220,22),Font=fontmedium(),Align=FONTF_CENTER,Color={255,200,0,255}}\r\n"
        "\t\tend\r\n"
        "\tend\r\n"
        "\tif XBOX or MultiplayerMode == MPMODE_LAN then");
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
        const bool isStartpoints = EndsWith(lower, "startpoints.bed");
        const bool isMainMenu = EndsWith(lower, "mainmenu.bed");
        const bool isMpMenu = EndsWith(lower, "multiplayermenu.bed");
        const bool isTemplates = EndsWith(lower, "/templates.bed") || EndsWith(lower, "\\templates.bed") || lower == "templates.bed";

        if (isChangeOpts || isCreateGame || isLobby || isHandicap || isStartpoints || isMainMenu || isMpMenu || isTemplates) {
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
            } else if (isStartpoints) {
                patched = PatchStartpointsBed(src);
            } else if (isMainMenu) {
                patched = PatchMainMenuOnlineCounter(src);
            } else if (isMpMenu) {
                patched = PatchMultiplayerMenuOnlineCounter(src);
            } else if (isTemplates) {
                patched = PatchTemplatesBed(src);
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
    g_savedNetStreamCount = 0;

    auto* gf = static_cast<uint8_t*>(gfPtr);
    const int32_t mode = gf ? *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) : 0;

    SavedPlayerInfo saved[kMaxSlots]{};
    bool hasMultiplayerAI = false;

    if (gf && mode == 6) {
        int aiCount = 0;
        int localCount = 0;
        int remoteCount = 0;
        for (int i = 0; i < GetEffectiveMaxSlots(); ++i) {
            uint8_t* pi = gf + GetPlayerInfoOffset() + i * kStride_PlayerInfo;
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
            } else if (saved[i].type == 1) {
                ++localCount;
            } else if (saved[i].type == 2) {
                ++remoteCount;
            }
        }
        int sessPlayers = -1;
        if (uint8_t* sess = GetSession()) {
            if (uint8_t* rs = GetReplicatedSession(sess)) {
                sessPlayers = GetSessionPlayersCount(rs);
            }
        }
        LogInfo("[BOTS] CreatePlayers pre-call: mode=%d rules=%d aiCount=%d local=%d remote=%d sessPlayers=%d",
                mode, *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_GameRules),
                aiCount, localCount, remoteCount, sessPlayers);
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
        uint8_t* pi = gf + GetPlayerInfoOffset() + slot * kStride_PlayerInfo;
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
    g_savedNetStreamCount = 0;
    ScopedLocalPlayersSwap swap(self);
    g_orig_NetPlayerHost_Shutdown(self, edx);
}

void __stdcall Hook_NetPlayerHost_UpdateNet(void* self) {
    // Guard against any 8-slot overrun corrupting Player + 0x6B4 (m_netCarStream)
    for (int i = 0; i < g_savedNetStreamCount; ++i) {
        uint8_t* p = g_savedNetStreams[i].player;
        if (!p) {
            continue;
        }
        void* cur = *reinterpret_cast<void**>(p + 0x6B4);
        if (cur != g_savedNetStreams[i].stream) {
            if (!g_savedNetStreams[i].loggedCorrupt) {
                g_savedNetStreams[i].loggedCorrupt = true;
                LogInfo("[BOTS] WARN: Player[%d] (p=%p id=%d type=%d) +0x6B4 changed %p -> %p (+6A8=%08X +6AC=%08X +6B0=%08X +6B8=%08X +6BC=%08X)",
                        i, p,
                        *reinterpret_cast<int32_t*>(p + kOff_Player_PlayerId),
                        *reinterpret_cast<int32_t*>(p + kOff_Player_Type),
                        g_savedNetStreams[i].stream, cur,
                        *reinterpret_cast<uint32_t*>(p + 0x6A8),
                        *reinterpret_cast<uint32_t*>(p + 0x6AC),
                        *reinterpret_cast<uint32_t*>(p + 0x6B0),
                        *reinterpret_cast<uint32_t*>(p + 0x6B8),
                        *reinterpret_cast<uint32_t*>(p + 0x6BC));
            }
            *reinterpret_cast<void**>(p + 0x6B4) = g_savedNetStreams[i].stream;
        }
    }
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

    if (evCat == 0x20 && (evId == 0x178B || evId == 0x178C || evId == 0x178E || evId == 0x1790)) {
        const char* tag = (evId == 0x178B) ? "FINISHED"
                        : (evId == 0x178C) ? "WRECKED"
                        : (evId == 0x1790) ? "DISCONNECTED"
                                           : "DNF";
        LogInfo("[BOTS] RaceScore event 0x%X (%s) player=%u time=%u", evId, tag, evPlayerId, evTime);

        if (evId == 0x178C || evId == 0x1790) {
            uint8_t* gf = GetGameFlow();
            if (gf && *reinterpret_cast<int32_t*>(gf + kOff_GameFlow_Mode) == 6) {
                *reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(self) + 0x28) = 1; // dirtyFlag = 1
                LogInfo("[BOTS] Marked RaceScoreManager dirty after MP %s (player=%u).",
                        (evId == 0x1790) ? "disconnect" : "wreck", evPlayerId);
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

bool InstallEarlySlotPatches() {
    if (g_slotExpansionActive.load()) {
        return true;
    }
    if (!IsSupportedSteamFlatOut2()) {
        return false;
    }

    // Static ~70 Hz (0.014s) minimum packet send interval (replaces vanilla 0.03s / 33 Hz cap)
    static const float s_minSendIntervalSec = 0.014f;
    const uint32_t minIntervalAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&s_minSendIntervalSec));

    struct DwordPatch { uintptr_t addr; uint32_t orig; uint32_t repl; };
    static constexpr DwordPatch kDwordPatches[] = {
        { 0x005215D3, 0x00004120, 0x00004600 }, // GameFlow heap alloc (+0x4E0 bytes)
        { 0x0045A49D, 0x00000614, 0x00004150 }, // GameFlow Lua PlayerInfo registration
        { 0x0045CD71, 0x00000614, 0x00004150 }, // GameFlow PlayerInfo[0].Car
        { 0x0045D885, 0x000005F4, 0x00004130 }, // GameFlow PlayerInfo memset #1 base
        { 0x0045D88D, 0x00000088, 0x00000110 }, // GameFlow PlayerInfo memset #1 dwords (16*0x44/4)
        { 0x0045D8F5, 0x000005F4, 0x00004130 }, // GameFlow PlayerInfo memset #2 base
        { 0x0045D8FD, 0x00000088, 0x00000110 }, // GameFlow PlayerInfo memset #2 dwords
        { 0x0045D9BD, 0x00000612, 0x0000414E }, // GameFlow PlayerInfo[slot].Name + 0x1E
        { 0x0045DA4E, 0x00000628, 0x00004164 }, // GameFlow::CreatePlayers loop base
        { 0x0045DDF8, 0x00000614, 0x00004150 }, // CreateAIPlayer writeback Car
        { 0x0045DE05, 0x00000618, 0x00004154 }, // CreateAIPlayer writeback CarSkin
        { 0x0045E405, 0x00000088, 0x00000110 }, // GameFlow PlayerInfo memset #3 dwords
        { 0x0045E40B, 0x000005F4, 0x00004130 }, // GameFlow PlayerInfo memset #3 base
        { 0x004610B0, 0x000005F4, 0x00004130 }, // GameFlow PlayerInfo serialize
        { 0x0046182A, 0x000005B0, 0x000040EC }, // Lua_GetPlayerName (1-based)
        { 0x00479930, 0x00000620, 0x0000415C }, // ScoreManager PlayerInfo.Type #1
        { 0x00479AFE, 0x00000620, 0x0000415C }, // ScoreManager PlayerInfo.Type #2
        { 0x0047AA01, 0x0000062C, 0x00004168 }, // ScoreManager::OnDisconnect PlayerInfo.PeerId
        { 0x0047AC27, 0x00000620, 0x0000415C }, // ScoreManager PlayerInfo.Type #3
        { 0x00484F6E, 0x00000620, 0x0000415C }, // HUD/Race PlayerInfo.Type
        { 0x00492DD3, 0x000005B0, 0x000040EC }, // IngameHUD 1-based Name
        { 0x00497178, 0x000005F4, 0x00004130 }, // IngameHUD PlayerInfo #1
        { 0x0049746B, 0x000005F4, 0x00004130 }, // IngameHUD PlayerInfo #2
        { 0x00498DD8, 0x000005F4, 0x00004130 }, // IngameHUD PlayerInfo #3
        { 0x00498EFB, 0x000005F4, 0x00004130 }, // IngameHUD PlayerInfo #4
        { 0x0049F17E, 0x000005F4, 0x00004130 }, // IngameHUD PlayerInfo #5
        { 0x004A24EA, 0x000005F4, 0x00004130 }, // IngameHUD PlayerInfo #6
        { 0x004DEA79, 0x000005F4, 0x00004130 }, // NetworkPlayerHost::OnStart
        { 0x004DF338, 0x00000634, 0x00004170 }, // NetworkPlayerHost::Shutdown Primary
        { 0x004DF362, 0x0000062C, 0x00004168 }, // NetworkPlayerHost::Shutdown PeerId
        { 0x004DF750, 0x00000634, 0x00004170 }, // NetworkPlayerHost::UpdateNetwork Primary #1
        { 0x004DFA30, 0x00000634, 0x00004170 }, // NetworkPlayerHost::UpdateNetwork Primary #2
        { 0x004DFF89, 0x00000634, 0x00004170 }, // NetworkPlayerHost::UpdateNetwork Primary #3
        { 0x004DFFBA, 0x0000062C, 0x00004168 }, // NetworkPlayerHost::UpdateNetwork PeerId #1
        { 0x004E00CF, 0x0000062C, 0x00004168 }, // NetworkPlayerHost::UpdateNetwork PeerId #2
        { 0x004EDC34, 0x00000008, 0x00000010 }, // Session::CreateSession m_readyFlags.resize(16)
        { 0x00508A86, 0xFFFFFF00, 0xFFFFFFE0 }, // Packet::Init voice reserve: -256 (746B payload) -> -32 (970B payload, fits all 15 cars + ACKs)
        { 0x0050BA86, 0x45800000, 0x46800000 }, // TFRC initial cwnd: 4096.0f -> 16384.0f (smooth 50 Hz on high-RTT)
        { 0x006500AF, 0x00300000, 0x01000000 }, // Race/Car heap (0x0069C8F0): 3 MB -> 16 MB
        { 0x0066450C, 0x46000000, 0x48800000 }, // Network TFRC upload cap: 8192.0f (8 KB/s) -> 262144.0f (256 KB/s)
    };

    // Pre-verify ALL patch sites before modifying a single byte!
    for (const auto& p : kDwordPatches) {
        if (*reinterpret_cast<const uint32_t*>(p.addr) != p.orig) {
            return false;
        }
    }
    if (*reinterpret_cast<const uint32_t*>(0x004E1D00) != 0x00892510 ||
        *reinterpret_cast<const uint32_t*>(0x004E1D05) != 0x000452A0 ||
        *reinterpret_cast<const uint32_t*>(0x004E1DC1) != 0x0083ED00 ||
        *reinterpret_cast<const uint32_t*>(0x004E1DC6) != 0x00040000 ||
        *reinterpret_cast<const uint32_t*>(0x00507480) != 0x0066454C ||
        *reinterpret_cast<const uint32_t*>(0x0050748F) != 0x0066454C ||
        *reinterpret_cast<const uint32_t*>(0x0050BC6D) != 0x0066454C ||
        *reinterpret_cast<const uint32_t*>(0x0050BC7C) != 0x0066454C) {
        return false;
    }
    if (*reinterpret_cast<const uint8_t*>(0x0045A5D9) != 0x08 ||
        *reinterpret_cast<const uint8_t*>(0x0045DC4F) != 0x08 ||
        *reinterpret_cast<const uint8_t*>(0x004EDC84) != 0x08 ||
        *reinterpret_cast<const uint8_t*>(0x0054D26C) != 0x75 ||
        *reinterpret_cast<const uint8_t*>(0x0054D2FF) != 0x75 ||
        *reinterpret_cast<const uint8_t*>(0x00507685) != 0x6A ||
        *reinterpret_cast<const uint8_t*>(0x00507686) != 0x14) {
        return false;
    }
    static constexpr uint8_t kSetupUpgradesOrig[9] = {0x83, 0xC0, 0x17, 0x6B, 0xC0, 0x44, 0x8B, 0x04, 0x28};
    static constexpr uint8_t kHudInitLbOrig[8]     = {0xC1, 0xFF, 0x02, 0x50, 0x89, 0x7C, 0x24, 0x20};
    static constexpr uint8_t kColCreditOrig[7]     = {0x4F, 0x8D, 0x77, 0x31, 0x6B, 0xF6, 0x1C};
    static constexpr uint8_t kDerbySortOrig[8]     = {0x8D, 0x44, 0x24, 0x64, 0x8D, 0x4C, 0x24, 0x44};
    static constexpr uint8_t kPeerStreamsOrig[15]  = {0x8D, 0x4D, 0x40, 0x89, 0x4D, 0x34, 0x89, 0x4D, 0x38, 0x8D, 0x55, 0x60, 0x89, 0x55, 0x3C};
    if (std::memcmp(reinterpret_cast<const void*>(0x0045DFED), kSetupUpgradesOrig, 9) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(0x004B7CC3), kHudInitLbOrig, 8) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(0x0046E47A), kColCreditOrig, 7) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(0x0047B37E), kDerbySortOrig, 8) != 0 ||
        std::memcmp(reinterpret_cast<const void*>(0x00508E85), kPeerStreamsOrig, 15) != 0) {
        return false;
    }

    // Allocate 2 MB backing buffers for the two fixed-size MP network/voice heaps
    // ([0x008D77B0] = 276 KB, [0x008D77B4] = 256 KB Speex voice heap which exhausts at 9+ players).
    static constexpr uint32_t kExpandedNetHeapSize = 0x00200000; // 2 MB each
    static void* s_netHeapBuf1 = nullptr;
    static void* s_netHeapBuf2 = nullptr;
    if (!s_netHeapBuf1) {
        s_netHeapBuf1 = VirtualAlloc(nullptr, kExpandedNetHeapSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    if (!s_netHeapBuf2) {
        s_netHeapBuf2 = VirtualAlloc(nullptr, kExpandedNetHeapSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    if (!s_netHeapBuf1 || !s_netHeapBuf2) {
        return false;
    }

    // Apply all patches atomically
    bool ok = true;
    for (const auto& p : kDwordPatches) {
        ok &= PatchDword(p.addr, p.orig, p.repl);
    }
    ok &= PatchDword(0x004E1D00, 0x00892510, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(s_netHeapBuf1)));
    ok &= PatchDword(0x004E1D05, 0x000452A0, kExpandedNetHeapSize);
    ok &= PatchDword(0x004E1DC1, 0x0083ED00, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(s_netHeapBuf2)));
    ok &= PatchDword(0x004E1DC6, 0x00040000, kExpandedNetHeapSize);
    ok &= PatchDword(0x00507480, 0x0066454C, minIntervalAddr);
    ok &= PatchDword(0x0050748F, 0x0066454C, minIntervalAddr);
    ok &= PatchDword(0x0050BC6D, 0x0066454C, minIntervalAddr);
    ok &= PatchDword(0x0050BC7C, 0x0066454C, minIntervalAddr);
    ok &= PatchByte(0x0045A5D9, 0x08, static_cast<uint8_t>(kMaxSlots));
    ok &= PatchByte(0x0045DC4F, 0x08, static_cast<uint8_t>(kMaxSlots));
    ok &= PatchByte(0x004EDC84, 0x08, static_cast<uint8_t>(kMaxSlots));
    // Allow fixed-size engine memory pools (e.g. 8-slot ReplicatedPlayer pool) to auto-grow
    // instead of aborting with "Out of poolmememory!".
    ok &= PatchByte(0x0054D26C, 0x75, 0xEB);
    ok &= PatchByte(0x0054D2FF, 0x75, 0xEB);
    // Reduce network send-thread WSAWaitForMultipleEvents timeout from 20 ms (0x14) to 4 ms (0x04)
    // so the 70 Hz (14 ms) send interval is actually achieved instead of sleeping 20 ms per tick.
    ok &= PatchByte(0x00507686, 0x14, 0x04);

    auto patchJumpStub = [](uintptr_t siteAddr, size_t len, const void* targetFn) -> bool {
        auto* site = reinterpret_cast<uint8_t*>(siteAddr);
        DWORD oldProt = 0;
        if (!VirtualProtect(site, len, PAGE_EXECUTE_READWRITE, &oldProt)) {
            return false;
        }
        const uintptr_t target = reinterpret_cast<uintptr_t>(targetFn);
        const int32_t rel = static_cast<int32_t>(target - (siteAddr + 5));
        site[0] = 0xE9;
        std::memcpy(site + 1, &rel, 4);
        for (size_t i = 5; i < len; ++i) {
            site[i] = 0x90;
        }
        FlushInstructionCache(GetCurrentProcess(), site, len);
        DWORD unused = 0;
        VirtualProtect(site, len, oldProt, &unused);
        return true;
    };

    if (ok) {
        ok &= patchJumpStub(0x0045DFED, 9, reinterpret_cast<const void*>(&Stub_SetupCarUpgrades_LoadUpgrades));
        ok &= patchJumpStub(0x004B7CC3, 8, reinterpret_cast<const void*>(&Stub_HUD_InitLeaderboard_Clamp8));
        ok &= patchJumpStub(0x0046E47A, 7, reinterpret_cast<const void*>(&Stub_Player_CollisionCredit_Clamp8));
        ok &= patchJumpStub(0x0047B37E, 8, reinterpret_cast<const void*>(&Stub_DerbyScore_SortBuf32));
        ok &= patchJumpStub(0x00508E85, 15, reinterpret_cast<const void*>(&Stub_PeerConn_InitStreams32));

        // Optional UTF-8 decoder for SB2 online browser hostname (fixes Cyrillic room names)
        static constexpr uint8_t kSb2HostWidenOrig[16] = {
            0x83, 0x7C, 0x24, 0x58, 0x10, 0x8B, 0x4C, 0x24,
            0x44, 0x73, 0x04, 0x8D, 0x4C, 0x24, 0x44, 0x8B
        };
        if (std::memcmp(reinterpret_cast<const void*>(0x0051AEA3), kSb2HostWidenOrig, 16) == 0) {
            patchJumpStub(0x0051AEA3, 50, reinterpret_cast<const void*>(&Stub_Sb2Hostname_Utf8ToWide));
        }
    }

    g_slotExpansionActive.store(ok);
    return ok;
}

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
    if (g_slotExpansionActive.load()) {
        ok &= CreateAddrHookOnly("GameFlow::CountPlayersType", kAddr_GameFlow_CountPlayersType, &Hook_GameFlow_CountPlayersType, &g_orig_CountPlayersType);
        ok &= CreateAddrHookOnly("GameFlow::AssignStartPositions", kAddr_GameFlow_AssignStartPositions, &Hook_GameFlow_AssignStartPositions, &g_orig_AssignStartPositions);
        ok &= CreateAddrHookOnly("Race::LoadCars", kAddr_Race_LoadCars, &Hook_Race_LoadCars, &g_orig_RaceLoadCars);
        ok &= CreateAddrHookOnly("Race::StepPhysics", kAddr_Race_StepPhysics, &Hook_Race_StepPhysics, &g_orig_RaceStepPhysics);
        ok &= CreateAddrHookOnly("Race::UpdateDamageQueues", kAddr_Race_UpdateDamageQueues, &Hook_Race_UpdateDamageQueues, &g_orig_RaceUpdateDamageQueues);
        ok &= CreateAddrHookOnly("HUD::RenderPositionsList", kAddr_HUD_RenderPositionsList, &Hook_HUD_RenderPositionsList, &g_orig_HudRenderPositionsList);
    }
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
    ok &= CreateAddrHookOnly("RemotePlayer::OnPacket", 0x004E2EF0, &Hook_RemotePlayer_OnPacket, &g_orig_RemotePlayer_OnPacket);
    ok &= CreateAddrHookOnly("RemotePlayer::StepResync", 0x004E3100, &Hook_RemotePlayer_StepResync, &g_orig_RemotePlayer_StepResync);
    ok &= CreateAddrHookOnly("ReplPlayer::DisconnectPeer", kAddr_ReplPlayer_DisconnectPeer, &Hook_ReplPlayer_DisconnectPeer, &g_orig_ReplPlayer_DisconnectPeer);

    if (ok) {
        ok &= EnableAddrHook("lua_load", kAddr_lua_load);
        ok &= EnableAddrHook("GameFlow::CreatePlayers", kAddr_GameFlow_CreatePlayers);
        if (g_slotExpansionActive.load()) {
            ok &= EnableAddrHook("GameFlow::CountPlayersType", kAddr_GameFlow_CountPlayersType);
            ok &= EnableAddrHook("GameFlow::AssignStartPositions", kAddr_GameFlow_AssignStartPositions);
            ok &= EnableAddrHook("Race::LoadCars", kAddr_Race_LoadCars);
            ok &= EnableAddrHook("Race::StepPhysics", kAddr_Race_StepPhysics);
            ok &= EnableAddrHook("Race::UpdateDamageQueues", kAddr_Race_UpdateDamageQueues);
            ok &= EnableAddrHook("HUD::RenderPositionsList", kAddr_HUD_RenderPositionsList);
        }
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
        ok &= EnableAddrHook("RemotePlayer::OnPacket", 0x004E2EF0);
        ok &= EnableAddrHook("RemotePlayer::StepResync", 0x004E3100);
        ok &= EnableAddrHook("ReplPlayer::DisconnectPeer", kAddr_ReplPlayer_DisconnectPeer);
    }

    g_botHooksInstalled.store(ok);
    LogInfo("[BOTS] Engine & native UI bot hooks installed (ok=%d, slots16=%d).",
            ok ? 1 : 0, g_slotExpansionActive.load() ? 1 : 0);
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
    if (g_slotExpansionActive.load()) {
        MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_GameFlow_CountPlayersType));
        MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_GameFlow_AssignStartPositions));
        MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_Race_LoadCars));
        MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_Race_StepPhysics));
        MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_Race_UpdateDamageQueues));
        MH_DisableHook(reinterpret_cast<LPVOID>(kAddr_HUD_RenderPositionsList));
    }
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
