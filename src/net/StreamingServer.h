#pragma once

#include "common/LockFreeRingBuffer.h"
#include "common/SonilinkProtocol.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Sonilink {

struct ClientInfo {
    uint32_t    tokenId = 0;
    std::string deviceName;
    std::string ipAddress;
    uint16_t    udpPort = 0;
    std::string connectedAt;
};

struct ServerStatusSnapshot {
    bool                    running = false;
    bool                    discoveryEnabled = true;
    bool                    localOnly = true;
    QualityPreset           quality = QualityPreset::Standard;
    double                  hostSampleRate = 48000.0;
    std::string             pairingCode;
    int                     pairingCodeRemainingSec = 0;
    bool                    pairingCodeExpired = false;
    bool                    pairingLockedOut = false;
    int                     lockoutRemainingSec = 0;
    std::string             localIpAddress;
    uint16_t                controlPort = kControlPort;
    uint16_t                audioPort = kAudioUdpPort;
    std::string             serverName;
    std::vector<ClientInfo> clients;
    uint64_t                packetsSent = 0;
    uint64_t                bytesSent = 0;
};

using StatusNotificationCallback = std::function<void(const std::string& message)>;

class StreamingServer {
public:
    StreamingServer();
    ~StreamingServer();

    // Non-copyable
    StreamingServer(const StreamingServer&) = delete;
    StreamingServer& operator=(const StreamingServer&) = delete;

    // Lifecycle
    bool start();
    void stop();
    bool isRunning() const noexcept { return m_running.load(); }

    // Configuration (UI/control thread)
    void setHostSampleRate(double sampleRate) noexcept;
    void setQualityPreset(QualityPreset preset);
    QualityPreset getQualityPreset() const noexcept { return m_quality.load(std::memory_order_relaxed); }
    void setDiscoveryEnabled(bool enabled);
    bool isDiscoveryEnabled() const noexcept { return m_discoveryEnabled.load(std::memory_order_relaxed); }
    void setLocalOnly(bool localOnly);
    bool isLocalOnly() const noexcept { return m_localOnly.load(std::memory_order_relaxed); }

    // Real-time audio-thread safe configuration (lock-free, allocation-free, no callbacks)
    void setQualityPresetFromAudioThread(QualityPreset preset) noexcept {
        m_quality.store(preset, std::memory_order_relaxed);
    }
    void setDiscoveryEnabledFromAudioThread(bool enabled) noexcept {
        m_discoveryEnabled.store(enabled, std::memory_order_relaxed);
    }
    void setLocalOnlyFromAudioThread(bool localOnly) noexcept {
        m_localOnly.store(localOnly, std::memory_order_relaxed);
    }

    // Custom port overrides (useful for unit tests)
    void setPorts(uint16_t discoveryPort, uint16_t controlPort, uint16_t audioPort);

    // Pairing code management
    std::string regeneratePairingCode(bool notify = true);
    void disconnectAllClients();
    bool disconnectClient(uint32_t tokenId);

    // Audio thread interface: MUST be non-blocking and allocation-free.
    void pushAudioFromAudioThread(const float* left, const float* right, size_t numFrames) noexcept;

    // Status & notifications
    ServerStatusSnapshot getStatus() const;
    void setNotificationCallback(StatusNotificationCallback cb);

    // Crypto helpers (public for testing)
    static std::string generateRandomHex(size_t numBytes);
    static std::string generatePairingCodeDigits(size_t digits = kPairingCodeLength);
    static std::string computeHmacSha256Hex(const std::string& key, const std::string& message);
    static bool constantTimeEquals(const std::string& a, const std::string& b);
    static bool isPrivateLanIp(const std::string& ip);
    static std::string detectLocalIpAddress();
    static std::string getComputerDisplayName();

private:
    struct InternalClient {
        uint32_t    tokenId = 0;
        std::string sessionId;
        std::string deviceName;
        std::string ipAddress;
        uint16_t    udpPort = 0;
        uint32_t    addrIpv4Net = 0; // network byte order
        std::string connectedAt;
        std::chrono::steady_clock::time_point lastSeen;
        uintptr_t   controlSocket = 0;
    };

    void emitNotification(const std::string& message);
    void discoveryThreadFunc();
    void controlAcceptThreadFunc();
    void handleControlClient(uintptr_t clientSock, std::string clientIp, uint32_t addrIpv4Net);
    void audioThreadFunc();
    void sendJsonLine(uintptr_t sock, const std::string& json);
    void pruneExpiredClientsAndCheckCode();

    // Minimal JSON helpers (no external JSON dependency)
    static std::string jsonEscape(const std::string& s);
    static std::string jsonGetString(const std::string& json, const std::string& key);
    static uint32_t    jsonGetUInt(const std::string& json, const std::string& key, uint32_t def = 0);

    LockFreeStereoRingBuffer m_ringBuffer;

    std::atomic<bool>          m_running{false};
    std::atomic<bool>          m_discoveryEnabled{true};
    std::atomic<bool>          m_localOnly{true};
    std::atomic<QualityPreset> m_quality{QualityPreset::Standard};
    std::atomic<double>        m_hostSampleRate{48000.0};
    std::atomic<uint64_t>      m_packetsSent{0};
    std::atomic<uint64_t>      m_bytesSent{0};

    uint16_t m_discoveryPort = kDiscoveryPort;
    uint16_t m_controlPort   = kControlPort;
    uint16_t m_audioPort     = kAudioUdpPort;

    mutable std::mutex m_stateMutex;
    std::string m_serverName;
    std::string m_localIp;
    std::string m_pairingCode;
    std::chrono::steady_clock::time_point m_codeCreatedAt;
    bool m_codeExpiredNotified = false;
    uint32_t m_failedAttempts = 0;
    std::chrono::steady_clock::time_point m_lockoutUntil;
    std::vector<InternalClient> m_clients;
    uint32_t m_nextTokenId = 1000;

    mutable std::mutex m_notifyMutex;
    StatusNotificationCallback m_notifyCb;
    std::string m_lastNotification;

    uintptr_t m_listenSocket    = ~static_cast<uintptr_t>(0);
    uintptr_t m_discoverySocket = ~static_cast<uintptr_t>(0);
    uintptr_t m_audioSocket     = ~static_cast<uintptr_t>(0);

    std::thread m_discoveryThread;
    std::thread m_controlThread;
    std::thread m_audioThread;

    bool m_wsaInitialized = false;
};

} // namespace Sonilink
