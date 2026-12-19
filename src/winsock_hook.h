#pragma once

#include <winsock2.h>
#include <cstdint>

namespace fo2mp {

bool InstallWinsockHooks();
void RemoveWinsockHooks();

// Raw Winsock helpers that bypass our hooks (used by SteamBridge for loopback injection/probing)
SOCKET CreateLoopbackSenderSocket(uint16_t* outBoundPortHost);
bool RawSendLoopback(SOCKET fromSock, uint16_t destPortHost, const void* data, int len);
void CloseRawSocket(SOCKET s);

} // namespace fo2mp
