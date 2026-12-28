#pragma once

#include <cstdint>

namespace Sonilink {

// Unique VST3 Class IDs (FUIDs) for Sonilink
// Processor: {7A9E4C21-5D3B-4F8A-B102-8E6C3A9D5F01}
static constexpr uint32_t kProcessorUID[4] = {
    0x7A9E4C21, 0x5D3B4F8A, 0xB1028E6C, 0x3A9D5F01
};

// Controller: {7A9E4C21-5D3B-4F8A-B102-8E6C3A9D5F02}
static constexpr uint32_t kControllerUID[4] = {
    0x7A9E4C21, 0x5D3B4F8A, 0xB1028E6C, 0x3A9D5F02
};

// VST3 Parameter IDs (exposed to both native UI and REAPER/OSARA generic UI)
enum ParamIDs : uint32_t {
    kParamStreamingEnabled = 100, // 0 = Stopped, 1 = Streaming
    kParamQualityPreset    = 101, // 0 = Low Bandwidth, 1 = Standard, 2 = High Quality (Studio)
    kParamDiscoveryEnabled = 102, // 0 = Off, 1 = On
    kParamLocalOnly        = 103, // 0 = Allow LAN/Any Private, 1 = Strict Local Subnet Only
    kParamInputLevelL      = 200, // Read-only meter [0..1]
    kParamInputLevelR      = 201, // Read-only meter [0..1]
    kParamConnectedClients = 202, // Read-only client count normalized
};

static constexpr const char* kPluginName       = "Sonilink";
static constexpr const char* kPluginVendor     = "Troy Torres";
static constexpr const char* kPluginUrl        = "https://github.com/Troy-music/sonilink";
static constexpr const char* kPluginEmail      = "https://github.com/Troy-music/sonilink/issues";
static constexpr const char* kPluginVersion    = "1.2.0";
static constexpr const char* kPluginTagline    = "Your Studio. Your Sound. Anywhere.";
static constexpr const char* kUpdateApiUrl     = "https://api.github.com/repos/Troy-music/sonilink/releases/latest";
static constexpr const char* kReleasesPageUrl  = "https://github.com/Troy-music/sonilink/releases/latest";

} // namespace Sonilink
