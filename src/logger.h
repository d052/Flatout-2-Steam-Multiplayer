#pragma once

#include <cstddef>

namespace fo2mp {

void InitLogger();
void ShutdownLogger();
void LogInfo(const char* fmt, ...);
void LogHexPreview(const char* tag, const void* data, int len);

} // namespace fo2mp
