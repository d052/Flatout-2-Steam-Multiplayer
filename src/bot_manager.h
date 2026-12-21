#pragma once

namespace fo2mp {

// Installs engine + Lua hooks for AI bots in multiplayer lobbies (Steam FlatOut 2 only).
// Safe no-op on unsupported binaries.
bool InstallBotHooks();

// Removes bot hooks and clears internal state.
void RemoveBotHooks();

} // namespace fo2mp
