#include "net/StreamingServer.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <sstream>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace Sonilink {

namespace {

std::string currentTimeString() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    struct tm localTm {};
    localtime_s(&localTm, &tt);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", localTm.tm_hour, localTm.tm_min, localTm.tm_sec);
    return std::string(buf);
}

std::string bytesToHex(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

int16_t floatToPcm16(float sample) noexcept {
    // Sanitize NaN / Inf to silence so bad upstream samples never crackle
    if (!(sample == sample) || sample == std::numeric_limits<float>::infinity() ||
        sample == -std::numeric_limits<float>::infinity()) {
        return 0;
    }
    if (sample > 1.0f) sample = 1.0f;
    else if (sample < -1.0f) sample = -1.0f;
    const float scaled = sample * 32767.0f;
    return static_cast<int16_t>((scaled >= 0.0f) ? (scaled + 0.5f) : (scaled - 0.5f));
}

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

// Precision sleep helper using Windows high-resolution waitable timer (~1 ms accuracy)
// instead of the default 15.6 ms system tick that causes bursty UDP packet jitter.
class HighResTimer {
public:
    HighResTimer() {
        m_handle = CreateWaitableTimerExW(
            nullptr, nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_ALL_ACCESS);
        if (!m_handle) {
            m_handle = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        }
    }
    ~HighResTimer() {
        if (m_handle) {
            CloseHandle(m_handle);
            m_handle = nullptr;
        }
    }
    HighResTimer(const HighResTimer&) = delete;
    HighResTimer& operator=(const HighResTimer&) = delete;

    void waitMs(double ms) const noexcept {
        if (m_handle) {
            LARGE_INTEGER due {};
            // Relative time in negative 100-ns units
            due.QuadPart = -static_cast<LONGLONG>(ms * 10000.0);
            if (due.QuadPart >= 0) due.QuadPart = -10000;
            if (SetWaitableTimer(m_handle, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(m_handle, static_cast<DWORD>(ms + 5.0));
                return;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

private:
    HANDLE m_handle = nullptr;
};

void closeSocketSafe(uintptr_t& sock) {
    if (sock != ~static_cast<uintptr_t>(0)) {
        closesocket(static_cast<SOCKET>(sock));
        sock = ~static_cast<uintptr_t>(0);
    }
}

} // namespace

StreamingServer::StreamingServer()
    : m_ringBuffer(65536) // ~1.36 sec at 48 kHz
    , m_serverName(getComputerDisplayName())
    , m_localIp(detectLocalIpAddress()) {
    WSADATA wsa {};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        m_wsaInitialized = true;
    }
    regeneratePairingCode(false);
}

StreamingServer::~StreamingServer() {
    stop();
    if (m_wsaInitialized) {
        WSACleanup();
        m_wsaInitialized = false;
    }
}

void StreamingServer::setPorts(uint16_t discoveryPort, uint16_t controlPort, uint16_t audioPort) {
    m_discoveryPort = discoveryPort;
    m_controlPort   = controlPort;
    m_audioPort     = audioPort;
}

void StreamingServer::setHostSampleRate(double sampleRate) noexcept {
    if (sampleRate >= 8000.0 && sampleRate <= 192000.0) {
        m_hostSampleRate.store(sampleRate, std::memory_order_relaxed);
    }
}

void StreamingServer::setQualityPreset(QualityPreset preset) {
    m_quality.store(preset, std::memory_order_relaxed);
    std::string msg = std::string("Streaming quality set to ") + getQualityDisplayName(static_cast<int>(preset));
    emitNotification(msg);
}

void StreamingServer::setDiscoveryEnabled(bool enabled) {
    m_discoveryEnabled.store(enabled, std::memory_order_relaxed);
    emitNotification(enabled ? "Automatic device discovery enabled" : "Automatic device discovery disabled");
}

void StreamingServer::setLocalOnly(bool localOnly) {
    m_localOnly.store(localOnly, std::memory_order_relaxed);
}

void StreamingServer::setNotificationCallback(StatusNotificationCallback cb) {
    std::lock_guard<std::mutex> lock(m_notifyMutex);
    m_notifyCb = std::move(cb);
}

void StreamingServer::emitNotification(const std::string& message) {
    StatusNotificationCallback cb;
    {
        std::lock_guard<std::mutex> lock(m_notifyMutex);
        // Deduplicate repeated identical announcements
        if (message == m_lastNotification) {
            return;
        }
        m_lastNotification = message;
        cb = m_notifyCb;
    }
    if (cb) {
        cb(message);
    }
}

std::string StreamingServer::generateRandomHex(size_t numBytes) {
    std::vector<uint8_t> buf(numBytes, 0);
    BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return bytesToHex(buf.data(), buf.size());
}

std::string StreamingServer::generatePairingCodeDigits(size_t digits) {
    std::string code;
    code.reserve(digits);
    for (size_t i = 0; i < digits; ++i) {
        uint8_t b = 0;
        // Rejection sampling to avoid modulo bias
        do {
            BCryptGenRandom(nullptr, &b, 1, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        } while (b >= 250);
        code.push_back(static_cast<char>('0' + (b % 10)));
    }
    return code;
}

std::string StreamingServer::computeHmacSha256Hex(const std::string& key, const std::string& message) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    DWORD hashObjSize = 0;
    DWORD cbData = 0;
    uint8_t digest[32] = {};

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
        return "";
    }

    if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(DWORD), &cbData, 0) != 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return "";
    }

    std::vector<uint8_t> hashObj(hashObjSize);
    NTSTATUS st = BCryptCreateHash(
        hAlg,
        &hHash,
        hashObj.data(),
        hashObjSize,
        reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),
        static_cast<ULONG>(key.size()),
        0
    );

    if (st == 0) {
        st = BCryptHashData(
            hHash,
            reinterpret_cast<PUCHAR>(const_cast<char*>(message.data())),
            static_cast<ULONG>(message.size()),
            0
        );
        if (st == 0) {
            st = BCryptFinishHash(hHash, digest, sizeof(digest), 0);
        }
        BCryptDestroyHash(hHash);
    }

    BCryptCloseAlgorithmProvider(hAlg, 0);
    return (st == 0) ? bytesToHex(digest, sizeof(digest)) : "";
}

bool StreamingServer::constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool StreamingServer::isPrivateLanIp(const std::string& ip) {
    IN_ADDR addr {};
    if (inet_pton(AF_INET, ip.c_str(), &addr) != 1) {
        return false;
    }
    const uint8_t* b = reinterpret_cast<const uint8_t*>(&addr);
    // 127.0.0.0/8 (loopback)
    if (b[0] == 127) return true;
    // 10.0.0.0/8
    if (b[0] == 10) return true;
    // 172.16.0.0/12
    if (b[0] == 172 && b[1] >= 16 && b[1] <= 31) return true;
    // 192.168.0.0/16
    if (b[0] == 192 && b[1] == 168) return true;
    // 169.254.0.0/16 (link-local)
    if (b[0] == 169 && b[1] == 254) return true;
    return false;
}

std::string StreamingServer::detectLocalIpAddress() {
    char hostName[256] = {};
    if (gethostname(hostName, sizeof(hostName)) != 0) {
        return "127.0.0.1";
    }

    addrinfo hints {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(hostName, nullptr, &hints, &result) != 0) {
        return "127.0.0.1";
    }

    std::string chosen = "127.0.0.1";
    for (addrinfo* ptr = result; ptr != nullptr; ptr = ptr->ai_next) {
        char ipStr[INET_ADDRSTRLEN] = {};
        auto* sin = reinterpret_cast<sockaddr_in*>(ptr->ai_addr);
        if (inet_ntop(AF_INET, &sin->sin_addr, ipStr, sizeof(ipStr))) {
            std::string candidate(ipStr);
            if (isPrivateLanIp(candidate) && candidate.rfind("127.", 0) != 0 && candidate.rfind("169.254.", 0) != 0) {
                chosen = candidate;
                break;
            }
            if (chosen == "127.0.0.1") {
                chosen = candidate;
            }
        }
    }
    freeaddrinfo(result);
    return chosen;
}

std::string StreamingServer::getComputerDisplayName() {
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(buf, &size)) {
        int utf8Len = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
        if (utf8Len > 1) {
            std::string out(utf8Len - 1, '\0');
            WideCharToMultiByte(CP_UTF8, 0, buf, -1, out.data(), utf8Len, nullptr, nullptr);
            return out;
        }
    }
    return "Sonilink Studio";
}

std::string StreamingServer::regeneratePairingCode(bool notify) {
    std::string code = generatePairingCodeDigits(kPairingCodeLength);
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_pairingCode = code;
        m_codeCreatedAt = std::chrono::steady_clock::now();
        m_codeExpiredNotified = false;
        m_failedAttempts = 0;
        m_lockoutUntil = std::chrono::steady_clock::time_point{};
    }
    if (notify) {
        // Clear deduplication briefly so repeating regenerate is announced
        {
            std::lock_guard<std::mutex> lock(m_notifyMutex);
            m_lastNotification.clear();
        }
        emitNotification("New pairing code generated: " + code);
    }
    return code;
}

void StreamingServer::disconnectAllClients() {
    std::vector<uintptr_t> socksToClose;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        for (auto& c : m_clients) {
            if (c.controlSocket != 0) {
                socksToClose.push_back(c.controlSocket);
            }
        }
        m_clients.clear();
    }
    for (uintptr_t s : socksToClose) {
        SOCKET sock = static_cast<SOCKET>(s);
        const char* bye = "{\"event\":\"shutdown\"}\n";
        send(sock, bye, static_cast<int>(std::strlen(bye)), 0);
        shutdown(sock, SD_BOTH);
        closesocket(sock);
    }
}

bool StreamingServer::disconnectClient(uint32_t tokenId) {
    std::string name;
    uintptr_t sock = 0;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto it = std::find_if(m_clients.begin(), m_clients.end(),
            [tokenId](const InternalClient& c) { return c.tokenId == tokenId; });
        if (it == m_clients.end()) return false;
        name = it->deviceName;
        sock = it->controlSocket;
        m_clients.erase(it);
    }
    if (sock != 0) {
        SOCKET s = static_cast<SOCKET>(sock);
        const char* bye = "{\"event\":\"disconnected\"}\n";
        send(s, bye, static_cast<int>(std::strlen(bye)), 0);
        shutdown(s, SD_BOTH);
    }
    emitNotification("Device disconnected: " + name);
    return true;
}

bool StreamingServer::start() {
    if (m_running.load()) return true;
    if (!m_wsaInitialized) return false;

    m_localIp = detectLocalIpAddress();
    m_ringBuffer.clear();
    m_packetsSent.store(0);
    m_bytesSent.store(0);

    // 1. Create TCP control/pairing socket
    SOCKET tcpSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (tcpSock == INVALID_SOCKET) {
        emitNotification("Failed to start streaming server: could not create control socket");
        return false;
    }
    BOOL reuse = TRUE;
    setsockopt(tcpSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in tcpAddr {};
    tcpAddr.sin_family = AF_INET;
    tcpAddr.sin_addr.s_addr = INADDR_ANY;
    tcpAddr.sin_port = htons(m_controlPort);

    if (bind(tcpSock, reinterpret_cast<sockaddr*>(&tcpAddr), sizeof(tcpAddr)) == SOCKET_ERROR ||
        listen(tcpSock, SOMAXCONN) == SOCKET_ERROR) {
        closesocket(tcpSock);
        emitNotification("Failed to start streaming server: control port busy");
        return false;
    }
    m_listenSocket = static_cast<uintptr_t>(tcpSock);

    // 2. Create UDP audio socket with enlarged send buffer & WMM/DSCP EF audio priority
    SOCKET audioSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (audioSock == INVALID_SOCKET) {
        closeSocketSafe(m_listenSocket);
        emitNotification("Failed to start streaming server: could not create audio socket");
        return false;
    }
    {
        int sndBuf = 262144; // 256 KB
        setsockopt(audioSock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndBuf), sizeof(sndBuf));
        int tos = 0xB8; // DSCP EF (46 << 2) for real-time audio QoS over Wi-Fi WMM
        setsockopt(audioSock, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof(tos));
    }
    sockaddr_in audioAddr {};
    audioAddr.sin_family = AF_INET;
    audioAddr.sin_addr.s_addr = INADDR_ANY;
    audioAddr.sin_port = htons(m_audioPort);
    if (bind(audioSock, reinterpret_cast<sockaddr*>(&audioAddr), sizeof(audioAddr)) == SOCKET_ERROR) {
        closesocket(audioSock);
        closeSocketSafe(m_listenSocket);
        emitNotification("Failed to start streaming server: audio port busy");
        return false;
    }
    m_audioSocket = static_cast<uintptr_t>(audioSock);

    // 3. Create UDP discovery socket
    SOCKET discSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (discSock != INVALID_SOCKET) {
        BOOL bcast = TRUE;
        setsockopt(discSock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));
        setsockopt(discSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        sockaddr_in discAddr {};
        discAddr.sin_family = AF_INET;
        discAddr.sin_addr.s_addr = INADDR_ANY;
        discAddr.sin_port = htons(m_discoveryPort);
        if (bind(discSock, reinterpret_cast<sockaddr*>(&discAddr), sizeof(discAddr)) == SOCKET_ERROR) {
            closesocket(discSock);
            discSock = INVALID_SOCKET;
        }
    }
    m_discoverySocket = (discSock != INVALID_SOCKET) ? static_cast<uintptr_t>(discSock) : ~static_cast<uintptr_t>(0);

    // Refresh pairing code if expired
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - m_codeCreatedAt).count();
        if (m_pairingCode.empty() || elapsed >= kPairingCodeExpirySec) {
            m_pairingCode = generatePairingCodeDigits(kPairingCodeLength);
            m_codeCreatedAt = std::chrono::steady_clock::now();
            m_codeExpiredNotified = false;
            m_failedAttempts = 0;
        }
    }

    m_running.store(true);
    m_controlThread   = std::thread(&StreamingServer::controlAcceptThreadFunc, this);
    m_audioThread     = std::thread(&StreamingServer::audioThreadFunc, this);
    m_discoveryThread = std::thread(&StreamingServer::discoveryThreadFunc, this);

    emitNotification("Streaming server started");
    return true;
}

void StreamingServer::stop() {
    if (!m_running.exchange(false)) return;

    disconnectAllClients();

    closeSocketSafe(m_listenSocket);
    closeSocketSafe(m_discoverySocket);
    closeSocketSafe(m_audioSocket);

    if (m_discoveryThread.joinable()) m_discoveryThread.join();
    if (m_controlThread.joinable())   m_controlThread.join();
    if (m_audioThread.joinable())     m_audioThread.join();

    emitNotification("Streaming server stopped");
}

void StreamingServer::pushAudioFromAudioThread(const float* left, const float* right, size_t numFrames) noexcept {
    if (!m_running.load(std::memory_order_relaxed)) return;
    m_ringBuffer.push(left, right, numFrames);
}

void StreamingServer::pruneExpiredClientsAndCheckCode() {
    std::vector<std::string> disconnectedNames;
    bool notifyExpired = false;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto now = std::chrono::steady_clock::now();

        for (auto it = m_clients.begin(); it != m_clients.end(); ) {
            auto age = std::chrono::duration_cast<std::chrono::seconds>(now - it->lastSeen).count();
            if (age > kClientTimeoutSec) {
                disconnectedNames.push_back(it->deviceName);
                it = m_clients.erase(it);
            } else {
                ++it;
            }
        }

        auto codeAge = std::chrono::duration_cast<std::chrono::seconds>(now - m_codeCreatedAt).count();
        if (codeAge >= static_cast<long long>(kPairingCodeExpirySec) && !m_codeExpiredNotified) {
            m_codeExpiredNotified = true;
            notifyExpired = true;
        }
    }

    for (const auto& name : disconnectedNames) {
        emitNotification("Device disconnected: " + name);
    }
    if (notifyExpired) {
        emitNotification("Pairing code expired. Generate a new code to pair devices.");
    }
}

ServerStatusSnapshot StreamingServer::getStatus() const {
    ServerStatusSnapshot snap;
    snap.running          = m_running.load();
    snap.discoveryEnabled = m_discoveryEnabled.load();
    snap.localOnly        = m_localOnly.load();
    snap.quality          = m_quality.load();
    snap.hostSampleRate   = m_hostSampleRate.load();
    snap.controlPort      = m_controlPort;
    snap.audioPort        = m_audioPort;
    snap.packetsSent      = m_packetsSent.load();
    snap.bytesSent        = m_bytesSent.load();

    std::lock_guard<std::mutex> lock(m_stateMutex);
    auto now = std::chrono::steady_clock::now();
    snap.serverName     = m_serverName;
    snap.localIpAddress = m_localIp;
    snap.pairingCode    = m_pairingCode;

    long long codeAge = std::chrono::duration_cast<std::chrono::seconds>(now - m_codeCreatedAt).count();
    if (codeAge >= static_cast<long long>(kPairingCodeExpirySec)) {
        snap.pairingCodeRemainingSec = 0;
        snap.pairingCodeExpired = true;
    } else {
        snap.pairingCodeRemainingSec = static_cast<int>(kPairingCodeExpirySec - codeAge);
        snap.pairingCodeExpired = false;
    }

    if (now < m_lockoutUntil) {
        snap.pairingLockedOut = true;
        snap.lockoutRemainingSec = static_cast<int>(
            std::chrono::duration_cast<std::chrono::seconds>(m_lockoutUntil - now).count()) + 1;
    }

    snap.clients.reserve(m_clients.size());
    for (const auto& c : m_clients) {
        snap.clients.push_back({ c.tokenId, c.deviceName, c.ipAddress, c.udpPort, c.connectedAt });
    }
    return snap;
}

void StreamingServer::discoveryThreadFunc() {
    auto lastBeacon = std::chrono::steady_clock::now() - std::chrono::seconds(10);

    while (m_running.load()) {
        pruneExpiredClientsAndCheckCode();

        SOCKET sock = static_cast<SOCKET>(m_discoverySocket);
        if (m_discoverySocket == ~static_cast<uintptr_t>(0)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }

        // Wait up to 200ms for incoming SONILINK_DISCOVER probe
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(sock, &readSet);
        timeval tv { 0, 200000 };

        int sel = select(0, &readSet, nullptr, nullptr, &tv);
        if (sel > 0 && FD_ISSET(sock, &readSet)) {
            char buf[256] = {};
            sockaddr_in from {};
            int fromLen = sizeof(from);
            int recvd = recvfrom(sock, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (recvd > 0 && m_discoveryEnabled.load()) {
                std::string msg(buf, recvd);
                if (msg.find("SONILINK_DISCOVER") != std::string::npos) {
                    char ipStr[INET_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET, &from.sin_addr, ipStr, sizeof(ipStr));
                    if (!m_localOnly.load() || isPrivateLanIp(ipStr)) {
                        ServerStatusSnapshot snap = getStatus();
                        std::ostringstream oss;
                        oss << "{\"service\":\"sonilink\",\"v\":1"
                            << ",\"name\":\"" << jsonEscape(snap.serverName) << "\""
                            << ",\"ip\":\"" << jsonEscape(snap.localIpAddress) << "\""
                            << ",\"tcpPort\":" << m_controlPort
                            << ",\"udpPort\":" << m_audioPort
                            << ",\"quality\":" << static_cast<int>(snap.quality)
                            << ",\"sampleRate\":" << static_cast<int>(snap.hostSampleRate)
                            << ",\"clients\":" << snap.clients.size()
                            << "}";
                        std::string reply = oss.str();
                        sendto(sock, reply.data(), static_cast<int>(reply.size()), 0,
                               reinterpret_cast<sockaddr*>(&from), fromLen);
                    }
                }
            }
        }

        // Periodic broadcast beacon (never includes pairing code)
        auto now = std::chrono::steady_clock::now();
        if (m_discoveryEnabled.load() &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - lastBeacon).count() >= 1500) {
            lastBeacon = now;
            ServerStatusSnapshot snap = getStatus();
            std::ostringstream oss;
            oss << "{\"service\":\"sonilink\",\"v\":1"
                << ",\"name\":\"" << jsonEscape(snap.serverName) << "\""
                << ",\"ip\":\"" << jsonEscape(snap.localIpAddress) << "\""
                << ",\"tcpPort\":" << m_controlPort
                << ",\"udpPort\":" << m_audioPort
                << ",\"quality\":" << static_cast<int>(snap.quality)
                << ",\"sampleRate\":" << static_cast<int>(snap.hostSampleRate)
                << ",\"clients\":" << snap.clients.size()
                << "}";
            std::string beacon = oss.str();

            sockaddr_in bcastAddr {};
            bcastAddr.sin_family = AF_INET;
            bcastAddr.sin_port = htons(m_discoveryPort);
            bcastAddr.sin_addr.s_addr = INADDR_BROADCAST;
            sendto(sock, beacon.data(), static_cast<int>(beacon.size()), 0,
                   reinterpret_cast<sockaddr*>(&bcastAddr), sizeof(bcastAddr));
        }
    }
}

void StreamingServer::controlAcceptThreadFunc() {
    while (m_running.load()) {
        SOCKET listenSock = static_cast<SOCKET>(m_listenSocket);
        if (m_listenSocket == ~static_cast<uintptr_t>(0)) break;

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(listenSock, &readSet);
        timeval tv { 0, 250000 };

        int sel = select(0, &readSet, nullptr, nullptr, &tv);
        if (sel <= 0 || !FD_ISSET(listenSock, &readSet)) continue;

        sockaddr_in clientAddr {};
        int addrLen = sizeof(clientAddr);
        SOCKET clientSock = accept(listenSock, reinterpret_cast<sockaddr*>(&clientAddr), &addrLen);
        if (clientSock == INVALID_SOCKET) continue;

        char ipStr[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &clientAddr.sin_addr, ipStr, sizeof(ipStr));
        std::string clientIp(ipStr);

        // Enforce local Wi-Fi/LAN-only security
        if (m_localOnly.load() && !isPrivateLanIp(clientIp)) {
            closesocket(clientSock);
            continue;
        }

        uint32_t addrNet = clientAddr.sin_addr.s_addr;
        std::thread(&StreamingServer::handleControlClient, this,
                    static_cast<uintptr_t>(clientSock), clientIp, addrNet).detach();
    }
}

void StreamingServer::sendJsonLine(uintptr_t sock, const std::string& json) {
    std::string line = json + "\n";
    send(static_cast<SOCKET>(sock), line.data(), static_cast<int>(line.size()), 0);
}

void StreamingServer::handleControlClient(uintptr_t clientSock, std::string clientIp, uint32_t addrIpv4Net) {
    SOCKET sock = static_cast<SOCKET>(clientSock);
    DWORD timeoutMs = 5000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    BOOL nodelay = TRUE;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    std::string nonce = generateRandomHex(16);
    std::string mySessionId;
    uint32_t myTokenId = 0;
    std::string myDeviceName = "Mobile Device";
    std::string recvBuf;
    char tmp[1024];

    while (m_running.load()) {
        int recvd = recv(sock, tmp, sizeof(tmp), 0);
        if (recvd == 0) break;
        if (recvd == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAETIMEDOUT) continue;
            break;
        }
        recvBuf.append(tmp, recvd);

        size_t nlPos;
        while ((nlPos = recvBuf.find('\n')) != std::string::npos) {
            std::string line = recvBuf.substr(0, nlPos);
            recvBuf.erase(0, nlPos + 1);
            if (line.empty()) continue;

            std::string cmd = jsonGetString(line, "cmd");
            if (cmd == "hello") {
                std::string name = jsonGetString(line, "deviceName");
                if (!name.empty()) myDeviceName = name;
                std::ostringstream oss;
                oss << "{\"ok\":true,\"nonce\":\"" << nonce << "\""
                    << ",\"serverName\":\"" << jsonEscape(m_serverName) << "\""
                    << ",\"version\":\"1.2.0\"}";
                sendJsonLine(clientSock, oss.str());
            } else if (cmd == "pair") {
                std::string proof = jsonGetString(line, "proof");
                std::string name  = jsonGetString(line, "deviceName");
                if (!name.empty()) myDeviceName = name;
                uint16_t clientUdpPort = static_cast<uint16_t>(jsonGetUInt(line, "udpPort", kAudioUdpPort + 1));

                bool ok = false;
                std::string errCode;
                uint32_t assignedToken = 0;
                std::string assignedSession;
                int outSampleRate = 48000;
                int outChannels = 2;
                int outQuality = 1;

                {
                    std::lock_guard<std::mutex> lock(m_stateMutex);
                    auto now = std::chrono::steady_clock::now();

                    if (now < m_lockoutUntil) {
                        errCode = "rate_limited";
                    } else if (std::chrono::duration_cast<std::chrono::seconds>(now - m_codeCreatedAt).count() >=
                               static_cast<long long>(kPairingCodeExpirySec)) {
                        errCode = "code_expired";
                    } else if (m_clients.size() >= kMaxClients) {
                        errCode = "max_clients";
                    } else {
                        std::string expected = computeHmacSha256Hex(m_pairingCode, nonce);
                        if (!expected.empty() && constantTimeEquals(expected, proof)) {
                            m_failedAttempts = 0;
                            assignedToken = m_nextTokenId++;
                            assignedSession = generateRandomHex(32);

                            QualityConfig qcfg = getQualityConfig(m_quality.load());
                            double hostSr = m_hostSampleRate.load();
                            outSampleRate = static_cast<int>((qcfg.preset == QualityPreset::LowBandwidth)
                                ? 24000.0
                                : ((hostSr == 44100.0) ? 44100.0 : 48000.0));
                            outChannels = qcfg.channels;
                            outQuality = static_cast<int>(qcfg.preset);

                            InternalClient c;
                            c.tokenId       = assignedToken;
                            c.sessionId     = assignedSession;
                            c.deviceName    = myDeviceName;
                            c.ipAddress     = clientIp;
                            c.udpPort       = clientUdpPort;
                            c.addrIpv4Net   = addrIpv4Net;
                            c.connectedAt   = currentTimeString();
                            c.lastSeen      = now;
                            c.controlSocket = clientSock;
                            m_clients.push_back(std::move(c));
                            ok = true;
                        } else {
                            m_failedAttempts++;
                            if (m_failedAttempts >= kMaxFailedAttempts) {
                                m_lockoutUntil = now + std::chrono::seconds(kLockoutDurationSec);
                                m_failedAttempts = 0;
                                errCode = "rate_limited";
                            } else {
                                errCode = "invalid_code";
                            }
                        }
                    }
                }

                if (ok) {
                    mySessionId = assignedSession;
                    myTokenId = assignedToken;
                    std::ostringstream oss;
                    oss << "{\"ok\":true"
                        << ",\"sessionId\":\"" << mySessionId << "\""
                        << ",\"tokenId\":" << myTokenId
                        << ",\"sampleRate\":" << outSampleRate
                        << ",\"channels\":" << outChannels
                        << ",\"udpPort\":" << m_audioPort
                        << ",\"quality\":" << outQuality
                        << "}";
                    sendJsonLine(clientSock, oss.str());
                    emitNotification("Device connected: " + myDeviceName);
                } else {
                    std::ostringstream oss;
                    oss << "{\"ok\":false,\"error\":\"" << errCode << "\"}";
                    sendJsonLine(clientSock, oss.str());
                    if (errCode == "rate_limited") {
                        emitNotification("Pairing temporarily locked due to repeated invalid attempts");
                    }
                }
            } else if (cmd == "ping") {
                std::string sid = jsonGetString(line, "sessionId");
                bool valid = false;
                {
                    std::lock_guard<std::mutex> lock(m_stateMutex);
                    for (auto& c : m_clients) {
                        if (c.sessionId == sid && !sid.empty()) {
                            c.lastSeen = std::chrono::steady_clock::now();
                            valid = true;
                            break;
                        }
                    }
                }
                if (valid) {
                    sendJsonLine(clientSock, "{\"ok\":true,\"pong\":true}");
                } else {
                    sendJsonLine(clientSock, "{\"ok\":false,\"error\":\"invalid_session\"}");
                }
            } else if (cmd == "disconnect") {
                sendJsonLine(clientSock, "{\"ok\":true}");
                goto cleanup;
            }
        }
    }

cleanup:
    if (myTokenId != 0) {
        bool removed = false;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            auto it = std::find_if(m_clients.begin(), m_clients.end(),
                [myTokenId](const InternalClient& c) { return c.tokenId == myTokenId; });
            if (it != m_clients.end()) {
                m_clients.erase(it);
                removed = true;
            }
        }
        if (removed) {
            emitNotification("Device disconnected: " + myDeviceName);
        }
    }
    closesocket(sock);
}

void StreamingServer::audioThreadFunc() {
    // Raise streaming thread priority so audio packet pacing stays smooth under load
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    HighResTimer timer;
    uint32_t sequence = 0;

    // Pre-allocate all working buffers ONCE (zero heap allocations in the streaming loop)
    constexpr size_t kMaxOutFramesPerPkt = 512;
    constexpr size_t kMaxPullFrames = 2048;
    std::vector<float> inputInterleaved(kMaxPullFrames * 2, 0.0f);
    std::vector<uint8_t> pkt(sizeof(AudioPacketHeader) + kMaxOutFramesPerPkt * 2 * sizeof(int16_t), 0);

    // Pre-allocated client snapshot vector
    struct ClientTarget {
        uint32_t tokenId;
        uint32_t addrNet;
        uint16_t port;
    };
    std::vector<ClientTarget> targets;
    targets.reserve(kMaxClients);

    // Anti-aliased fractional resampler state
    double resamplePhase = 0.0;
    float prevL = 0.0f, prevR = 0.0f;
    float aaSumL = 0.0f, aaSumR = 0.0f;
    int aaCount = 0;
    double lastRatio = 1.0;

    // Output PCM staging ring (frames accumulated until we have an exact fixed-size packet)
    constexpr size_t kOutQueueCap = 4096;
    std::vector<int16_t> outQueue(kOutQueueCap * 2, 0);
    size_t outQueueFrames = 0;
    uint32_t lastOutSr = 0;
    uint8_t lastChannels = 0;

    auto nextSendTime = std::chrono::steady_clock::now();

    while (m_running.load(std::memory_order_acquire)) {
        const QualityConfig qcfg = getQualityConfig(m_quality.load(std::memory_order_relaxed));
        const double hostSr = m_hostSampleRate.load(std::memory_order_relaxed);
        const uint32_t outSr = (qcfg.preset == QualityPreset::LowBandwidth)
            ? 24000u
            : ((hostSr == 44100.0) ? 44100u : 48000u);
        const uint8_t outCh = qcfg.channels;
        const uint16_t pktFrames = qcfg.framesPerPacket;
        const double ratio = hostSr / static_cast<double>(outSr);

        // Reset staging queue cleanly if stream format changed on the fly
        if (outSr != lastOutSr || outCh != lastChannels || std::fabs(ratio - lastRatio) > 0.0005) {
            outQueueFrames = 0;
            resamplePhase = 0.0;
            prevL = 0.0f; prevR = 0.0f;
            aaSumL = 0.0f; aaSumR = 0.0f;
            aaCount = 0;
            lastOutSr = outSr;
            lastChannels = outCh;
            lastRatio = ratio;
            nextSendTime = std::chrono::steady_clock::now();
        }

        // Snapshot authenticated clients without heap allocation
        targets.clear();
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            for (const auto& c : m_clients) {
                targets.push_back({ c.tokenId, c.addrIpv4Net, c.udpPort });
            }
        }

        if (targets.empty()) {
            // Keep ring buffer fresh while idle so newly connected clients get live audio immediately
            const size_t avail = m_ringBuffer.availableFrames();
            if (avail > 0) {
                m_ringBuffer.discard(avail);
            }
            outQueueFrames = 0;
            resamplePhase = 0.0;
            aaSumL = 0.0f; aaSumR = 0.0f; aaCount = 0;
            timer.waitMs(2.0);
            nextSendTime = std::chrono::steady_clock::now();
            continue;
        }

        // Cap ring-buffer latency to ~100 ms; if a stall caused buildup, skip smoothly to ~20 ms
        const size_t maxLatencyFrames = static_cast<size_t>(hostSr * 0.10);
        const size_t targetLatencyFrames = static_cast<size_t>(hostSr * 0.02);
        const size_t avail = m_ringBuffer.availableFrames();
        if (avail > maxLatencyFrames && avail > targetLatencyFrames) {
            m_ringBuffer.discard(avail - targetLatencyFrames);
            outQueueFrames = 0;
            resamplePhase = 0.0;
            aaSumL = 0.0f; aaSumR = 0.0f; aaCount = 0;
        }

        // Pull available input frames and convert/resample into outQueue
        const size_t curAvail = m_ringBuffer.availableFrames();
        const size_t neededOut = (outQueueFrames < pktFrames) ? (pktFrames - outQueueFrames) : 0;
        if (curAvail > 0 && outQueueFrames < (kOutQueueCap - 64)) {
            size_t maxToPull = std::min<size_t>(curAvail, kMaxPullFrames);
            if (neededOut > 0) {
                const size_t wantIn = static_cast<size_t>(std::ceil(neededOut * ratio)) + 2;
                maxToPull = std::min<size_t>(maxToPull, std::max<size_t>(wantIn, 64));
            }
            const size_t pulled = m_ringBuffer.pop(inputInterleaved.data(), maxToPull);
            if (pulled > 0) {
                if (std::fabs(ratio - 1.0) < 0.0005) {
                    // Unity sample rate: direct high-precision conversion
                    for (size_t i = 0; i < pulled && outQueueFrames < kOutQueueCap; ++i) {
                        const float l = inputInterleaved[i * 2];
                        const float r = inputInterleaved[i * 2 + 1];
                        if (outCh == 1) {
                            outQueue[outQueueFrames] = floatToPcm16(0.5f * (l + r));
                        } else {
                            outQueue[outQueueFrames * 2]     = floatToPcm16(l);
                            outQueue[outQueueFrames * 2 + 1] = floatToPcm16(r);
                        }
                        ++outQueueFrames;
                    }
                } else if (ratio > 1.0) {
                    // Downsampling (e.g. 96k->48k or 48k->24k): boxcar anti-aliasing average per output step
                    for (size_t i = 0; i < pulled && outQueueFrames < kOutQueueCap; ++i) {
                        aaSumL += inputInterleaved[i * 2];
                        aaSumR += inputInterleaved[i * 2 + 1];
                        ++aaCount;
                        resamplePhase += 1.0;
                        if (resamplePhase >= ratio) {
                            const float inv = (aaCount > 0) ? (1.0f / static_cast<float>(aaCount)) : 0.0f;
                            const float l = aaSumL * inv;
                            const float r = aaSumR * inv;
                            if (outCh == 1) {
                                outQueue[outQueueFrames] = floatToPcm16(0.5f * (l + r));
                            } else {
                                outQueue[outQueueFrames * 2]     = floatToPcm16(l);
                                outQueue[outQueueFrames * 2 + 1] = floatToPcm16(r);
                            }
                            ++outQueueFrames;
                            resamplePhase -= ratio;
                            aaSumL = 0.0f;
                            aaSumR = 0.0f;
                            aaCount = 0;
                        }
                    }
                } else {
                    // Upsampling (ratio < 1.0): smooth linear interpolation
                    for (size_t i = 0; i < pulled && outQueueFrames < kOutQueueCap; ++i) {
                        const float curL = inputInterleaved[i * 2];
                        const float curR = inputInterleaved[i * 2 + 1];
                        while (resamplePhase < 1.0 && outQueueFrames < kOutQueueCap) {
                            const float t = static_cast<float>(resamplePhase);
                            const float l = prevL + (curL - prevL) * t;
                            const float r = prevR + (curR - prevR) * t;
                            if (outCh == 1) {
                                outQueue[outQueueFrames] = floatToPcm16(0.5f * (l + r));
                            } else {
                                outQueue[outQueueFrames * 2]     = floatToPcm16(l);
                                outQueue[outQueueFrames * 2 + 1] = floatToPcm16(r);
                            }
                            ++outQueueFrames;
                            resamplePhase += ratio;
                        }
                        resamplePhase -= 1.0;
                        prevL = curL;
                        prevR = curR;
                    }
                }
            }
        }

        // Wait until we have a full fixed-size packet
        if (outQueueFrames < pktFrames) {
            timer.waitMs(1.0);
            continue;
        }

        SOCKET udpSock = static_cast<SOCKET>(m_audioSocket);
        if (m_audioSocket == ~static_cast<uintptr_t>(0)) {
            timer.waitMs(1.0);
            continue;
        }

        // Smooth packet pacing: send at most a couple packets per tick to prevent Wi-Fi bursts
        const auto pktDuration = std::chrono::microseconds(
            static_cast<int64_t>((static_cast<double>(pktFrames) * 1000000.0) / static_cast<double>(outSr)));

        while (outQueueFrames >= pktFrames && m_running.load(std::memory_order_relaxed)) {
            const size_t payloadBytes = static_cast<size_t>(pktFrames) * outCh * sizeof(int16_t);
            const size_t totalBytes = sizeof(AudioPacketHeader) + payloadBytes;

            AudioPacketHeader hdr {};
            hdr.magic        = kAudioPacketMagic;
            hdr.sequence     = ++sequence;
            hdr.sampleRateHz = static_cast<uint16_t>(outSr);
            hdr.channels     = outCh;
            hdr.format       = kAudioFormatPCM16;
            hdr.frameCount   = pktFrames;
            hdr.flags        = static_cast<uint16_t>(static_cast<int>(qcfg.preset) & 0x03);

            std::memcpy(pkt.data() + sizeof(AudioPacketHeader), outQueue.data(), payloadBytes);

            for (const auto& t : targets) {
                hdr.tokenId = t.tokenId;
                std::memcpy(pkt.data(), &hdr, sizeof(AudioPacketHeader));
                sockaddr_in dst {};
                dst.sin_family = AF_INET;
                dst.sin_addr.s_addr = t.addrNet;
                dst.sin_port = htons(t.port);
                const int sent = sendto(udpSock, reinterpret_cast<const char*>(pkt.data()),
                                        static_cast<int>(totalBytes), 0,
                                        reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
                if (sent > 0) {
                    m_packetsSent.fetch_add(1, std::memory_order_relaxed);
                    m_bytesSent.fetch_add(static_cast<uint64_t>(sent), std::memory_order_relaxed);
                }
            }

            // Shift remaining frames in staging queue down
            const size_t remainingSamples = (outQueueFrames - pktFrames) * outCh;
            if (remainingSamples > 0) {
                std::memmove(outQueue.data(),
                             outQueue.data() + static_cast<size_t>(pktFrames) * outCh,
                             remainingSamples * sizeof(int16_t));
            }
            outQueueFrames -= pktFrames;

            // Pace next packet gently if we have another queued up
            const auto now = std::chrono::steady_clock::now();
            if (now > nextSendTime + std::chrono::milliseconds(25)) {
                nextSendTime = now;
            } else {
                nextSendTime += pktDuration;
            }
            if (outQueueFrames >= pktFrames) {
                const auto waitUs = std::chrono::duration_cast<std::chrono::microseconds>(nextSendTime - now).count();
                if (waitUs > 500) {
                    timer.waitMs(static_cast<double>(waitUs) / 1000.0);
                }
            }
        }
    }
}

std::string StreamingServer::jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

std::string StreamingServer::jsonGetString(const std::string& json, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return "";
    pos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (pos == std::string::npos || json[pos] != '\"') return "";
    ++pos;
    std::string out;
    while (pos < json.size() && json[pos] != '\"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            switch (json[pos]) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default:  out.push_back(json[pos]); break;
            }
        } else {
            out.push_back(json[pos]);
        }
        ++pos;
    }
    return out;
}

uint32_t StreamingServer::jsonGetUInt(const std::string& json, const std::string& key, uint32_t def) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return def;
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return def;
    pos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (pos == std::string::npos) return def;
    uint32_t val = 0;
    bool found = false;
    while (pos < json.size() && json[pos] >= '0' && json[pos] <= '9') {
        val = val * 10 + static_cast<uint32_t>(json[pos] - '0');
        found = true;
        ++pos;
    }
    return found ? val : def;
}

} // namespace Sonilink
