#pragma once

namespace fo2mp {

// Early synchronous binary patches installed in DllMain BEFORE FlatOut2.exe runs WinMain
// (expands GameFlow heap allocation & relocates PlayerInfo[8] -> PlayerInfo[16]).
bool InstallEarlySlotPatches();

// Installs engine + Lua hooks for AI bots in multiplayer lobbies (Steam FlatOut 2 only).
// Safe no-op on unsupported binaries.
bool InstallBotHooks();

// Removes bot hooks and clears internal state.
void RemoveBotHooks();

} // namespace fo2mp
