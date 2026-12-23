#pragma once

namespace fo2mp {

// Current mod semantic version (bump on each release)
constexpr int kModVersionMajor = 1;
constexpr int kModVersionMinor = 2;
constexpr int kModVersionPatch = 0;

// Starts a one-shot non-blocking background check against GitHub latest release.
void StartUpdateCheckAsync();

// Returns true if a newer release is available on GitHub and populates outMajor/outMinor/outPatch.
bool GetAvailableUpdateVersion(int* outMajor, int* outMinor, int* outPatch);

} // namespace fo2mp
