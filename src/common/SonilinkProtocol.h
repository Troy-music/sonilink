#pragma once

#include <cstdint>
#include <cstring>

namespace Sonilink {

// Default network ports (local Wi-Fi LAN only)
static constexpr uint16_t kDiscoveryPort = 45450; // UDP broadcast/probe
static constexpr uint16_t kControlPort   = 45451; // TCP pairing/auth/control
static constexpr uint16_t kAudioUdpPort  = 45452; // UDP real-time audio stream

// Security & limits
static constexpr size_t   kPairingCodeLength    = 6;
static constexpr uint32_t kPairingCodeExpirySec = 300;   // 5 minutes
static constexpr uint32_t kMaxFailedAttempts    = 5;     // Per-IP/global lockout threshold
static constexpr uint32_t kLockoutDurationSec   = 30;    // Seconds locked after max failures
static constexpr size_t   kMaxClients           = 8;     // Max simultaneous mobile receivers
static constexpr uint32_t kClientTimeoutSec     = 15;    // Drop client if no ping received

// Audio packet header (little-endian, 20 bytes)
static constexpr uint32_t kAudioPacketMagic     = 0x4B4E4C53u; // "SLNK"
static constexpr uint8_t  kAudioFormatPCM16     = 1;

#pragma pack(push, 1)
struct AudioPacketHeader {
    uint32_t magic;        // kAudioPacketMagic
    uint32_t tokenId;      // Authenticated client session token ID
    uint32_t sequence;     // Monotonic packet sequence number
    uint16_t sampleRateHz; // Stream sample rate (e.g., 24000, 44100, 48000)
    uint8_t  channels;     // 1 = mono, 2 = stereo
    uint8_t  format;       // kAudioFormatPCM16
    uint16_t frameCount;   // Number of audio frames in payload
    uint16_t flags;        // Low 2 bits = quality preset index
};
#pragma pack(pop)

static_assert(sizeof(AudioPacketHeader) == 20, "AudioPacketHeader must be exactly 20 bytes");

enum class QualityPreset : int {
    LowBandwidth = 0, // 24 kHz Mono PCM16, 256 frames (~10.7 ms/pkt, ~384 kbps)
    Standard     = 1, // Up to 48 kHz Stereo PCM16, 256 frames (~5.3 ms/pkt, ~1.5 Mbps)
    HighQuality  = 2, // Up to 48 kHz Stereo PCM16, 128 frames (~2.7 ms/pkt, ultra-low latency)
};

struct QualityConfig {
    QualityPreset preset;
    const char*   name;
    uint32_t      targetSampleRate;
    uint8_t       channels;
    uint16_t      framesPerPacket;
};

inline QualityConfig getQualityConfig(QualityPreset preset) {
    switch (preset) {
        case QualityPreset::LowBandwidth:
            return { preset, "Low Bandwidth (24 kHz Mono, ~384 kbps)", 24000, 1, 256 };
        case QualityPreset::HighQuality:
            return { preset, "High Quality Studio (48 kHz Stereo, Low Latency)", 48000, 2, 128 };
        case QualityPreset::Standard:
        default:
            return { QualityPreset::Standard, "Standard (48 kHz Stereo, Balanced)", 48000, 2, 256 };
    }
}

inline const char* getQualityDisplayName(int presetIndex) {
    switch (presetIndex) {
        case 0: return "Low Bandwidth (24 kHz Mono)";
        case 1: return "Standard (48 kHz Stereo)";
        case 2: return "High Quality Studio (48 kHz Stereo, Low Latency)";
        default: return "Standard (48 kHz Stereo)";
    }
}

} // namespace Sonilink
