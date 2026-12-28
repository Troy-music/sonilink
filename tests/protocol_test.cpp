#include "common/LockFreeRingBuffer.h"
#include "common/SonilinkProtocol.h"
#include "net/StreamingServer.h"
#include "net/UpdateChecker.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> " << #expr << std::endl; std::exit(1); } } while (0)
#ifdef assert
#undef assert
#endif
#define assert(expr) CHECK(expr)

using namespace Sonilink;

static void testRingBuffer() {
    LockFreeStereoRingBuffer rb(1024);
    assert(rb.availableFrames() == 0);

    std::vector<float> l(300), r(300);
    for (size_t i = 0; i < 300; ++i) {
        l[i] = static_cast<float>(i) / 300.0f;
        r[i] = -l[i];
    }
    assert(rb.push(l.data(), r.data(), 300) == 300);
    assert(rb.availableFrames() == 300);

    std::vector<float> out(600);
    assert(rb.pop(out.data(), 300) == 300);
    assert(rb.availableFrames() == 0);

    for (size_t i = 0; i < 300; ++i) {
        assert(std::fabs(out[i * 2] - l[i]) < 1e-6f);
        assert(std::fabs(out[i * 2 + 1] - r[i]) < 1e-6f);
    }

    // Wraparound test
    for (int iter = 0; iter < 10; ++iter) {
        assert(rb.push(l.data(), r.data(), 300) == 300);
        assert(rb.pop(out.data(), 300) == 300);
    }
    std::cout << "[PASS] LockFreeStereoRingBuffer\n";
}

static void testSecurityHelpers() {
    std::string c1 = StreamingServer::generatePairingCodeDigits(6);
    std::string c2 = StreamingServer::generatePairingCodeDigits(6);
    assert(c1.size() == 6);
    for (char ch : c1) assert(ch >= '0' && ch <= '9');

    std::string mac1 = StreamingServer::computeHmacSha256Hex("123456", "deadbeef");
    std::string mac2 = StreamingServer::computeHmacSha256Hex("123456", "deadbeef");
    std::string mac3 = StreamingServer::computeHmacSha256Hex("654321", "deadbeef");
    assert(mac1.size() == 64);
    assert(StreamingServer::constantTimeEquals(mac1, mac2));
    assert(!StreamingServer::constantTimeEquals(mac1, mac3));

    assert(StreamingServer::isPrivateLanIp("127.0.0.1"));
    assert(StreamingServer::isPrivateLanIp("192.168.1.42"));
    assert(StreamingServer::isPrivateLanIp("10.0.0.5"));
    assert(StreamingServer::isPrivateLanIp("172.16.5.10"));
    assert(!StreamingServer::isPrivateLanIp("8.8.8.8"));
    assert(!StreamingServer::isPrivateLanIp("1.1.1.1"));
    assert(!StreamingServer::isPrivateLanIp("172.32.0.1"));

    std::cout << "[PASS] Security helpers (RNG, HMAC-SHA256, constant-time eq, LAN filter)\n";
    (void)c2;
}

static std::string recvLine(SOCKET s) {
    std::string line;
    char ch = 0;
    while (true) {
        int n = recv(s, &ch, 1, 0);
        if (n <= 0) break;
        if (ch == '\n') break;
        line.push_back(ch);
    }
    return line;
}

static void testEndToEndStreaming() {
    constexpr uint16_t kTestDisc  = 46450;
    constexpr uint16_t kTestCtrl  = 46451;
    constexpr uint16_t kTestAudio = 46452;
    constexpr uint16_t kClientUdp = 46453;

    StreamingServer server;
    server.setPorts(kTestDisc, kTestCtrl, kTestAudio);
    server.setHostSampleRate(48000.0);
    server.setQualityPreset(QualityPreset::Standard);

    std::vector<std::string> notes;
    server.setNotificationCallback([&](const std::string& msg) {
        notes.push_back(msg);
    });

    assert(server.start());
    std::string code = server.getStatus().pairingCode;
    assert(code.size() == 6);

    // 1. Bind client UDP receive socket
    SOCKET udpRecv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(udpRecv != INVALID_SOCKET);
    DWORD rcvTimeout = 1500;
    setsockopt(udpRecv, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeout), sizeof(rcvTimeout));
    sockaddr_in udpAddr {};
    udpAddr.sin_family = AF_INET;
    udpAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    udpAddr.sin_port = htons(kClientUdp);
    assert(bind(udpRecv, reinterpret_cast<sockaddr*>(&udpAddr), sizeof(udpAddr)) == 0);

    // 2. Test UDP discovery probe
    SOCKET discClient = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    setsockopt(discClient, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeout), sizeof(rcvTimeout));
    sockaddr_in serverDiscAddr {};
    serverDiscAddr.sin_family = AF_INET;
    serverDiscAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    serverDiscAddr.sin_port = htons(kTestDisc);
    const char* probe = "SONILINK_DISCOVER";
    sendto(discClient, probe, static_cast<int>(std::strlen(probe)), 0,
           reinterpret_cast<sockaddr*>(&serverDiscAddr), sizeof(serverDiscAddr));
    char discBuf[512] = {};
    int discLen = recvfrom(discClient, discBuf, sizeof(discBuf) - 1, 0, nullptr, nullptr);
    assert(discLen > 0);
    std::string discReply(discBuf, discLen);
    assert(discReply.find("\"service\":\"sonilink\"") != std::string::npos);
    assert(discReply.find(code) == std::string::npos); // Pairing code MUST NEVER be broadcast
    closesocket(discClient);

    // 3. Connect TCP control socket & perform challenge-response pairing
    SOCKET tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(tcp != INVALID_SOCKET);
    sockaddr_in tcpAddr {};
    tcpAddr.sin_family = AF_INET;
    tcpAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    tcpAddr.sin_port = htons(kTestCtrl);
    assert(connect(tcp, reinterpret_cast<sockaddr*>(&tcpAddr), sizeof(tcpAddr)) == 0);

    const char* hello = "{\"cmd\":\"hello\",\"deviceName\":\"UnitTestPhone\"}\n";
    send(tcp, hello, static_cast<int>(std::strlen(hello)), 0);
    std::string helloReply = recvLine(tcp);
    assert(helloReply.find("\"ok\":true") != std::string::npos);

    size_t nPos = helloReply.find("\"nonce\":\"");
    assert(nPos != std::string::npos);
    nPos += 9;
    std::string nonce = helloReply.substr(nPos, helloReply.find('\"', nPos) - nPos);

    // 3a. Verify wrong code is rejected
    std::string badProof = StreamingServer::computeHmacSha256Hex("000000", nonce);
    if (code == "000000") badProof = StreamingServer::computeHmacSha256Hex("999999", nonce);
    std::string badReq = "{\"cmd\":\"pair\",\"proof\":\"" + badProof + "\",\"deviceName\":\"Bad\",\"udpPort\":" + std::to_string(kClientUdp) + "}\n";
    send(tcp, badReq.data(), static_cast<int>(badReq.size()), 0);
    std::string badReply = recvLine(tcp);
    assert(badReply.find("\"ok\":false") != std::string::npos);

    // 3b. Verify correct code succeeds
    std::string goodProof = StreamingServer::computeHmacSha256Hex(code, nonce);
    std::string goodReq = "{\"cmd\":\"pair\",\"proof\":\"" + goodProof + "\",\"deviceName\":\"UnitTestPhone\",\"udpPort\":" + std::to_string(kClientUdp) + "}\n";
    send(tcp, goodReq.data(), static_cast<int>(goodReq.size()), 0);
    std::string goodReply = recvLine(tcp);
    assert(goodReply.find("\"ok\":true") != std::string::npos);
    assert(goodReply.find("\"tokenId\":") != std::string::npos);

    // 4. Push 440 Hz sine wave audio and receive UDP audio packet
    constexpr size_t kFrames = 512;
    std::vector<float> sineL(kFrames), sineR(kFrames);
    for (size_t i = 0; i < kFrames; ++i) {
        float s = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
        sineL[i] = s;
        sineR[i] = s;
    }
    server.pushAudioFromAudioThread(sineL.data(), sineR.data(), kFrames);

    uint8_t pkt[2048] = {};
    int pktLen = recvfrom(udpRecv, reinterpret_cast<char*>(pkt), sizeof(pkt), 0, nullptr, nullptr);
    assert(pktLen > static_cast<int>(sizeof(AudioPacketHeader)));

    AudioPacketHeader hdr {};
    std::memcpy(&hdr, pkt, sizeof(AudioPacketHeader));
    assert(hdr.magic == kAudioPacketMagic);
    assert(hdr.channels == 2);
    assert(hdr.sampleRateHz == 48000);
    assert(hdr.format == kAudioFormatPCM16);
    assert(hdr.frameCount > 0);
    assert(pktLen == static_cast<int>(sizeof(AudioPacketHeader) + hdr.frameCount * hdr.channels * sizeof(int16_t)));

    // Verify clean disconnect
    const char* bye = "{\"cmd\":\"disconnect\"}\n";
    send(tcp, bye, static_cast<int>(std::strlen(bye)), 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    closesocket(tcp);
    closesocket(udpRecv);
    server.stop();

    assert(!notes.empty());
    std::cout << "[PASS] End-to-end discovery, pairing auth, UDP audio stream, disconnect ("
              << pktLen << " byte packet, " << hdr.frameCount << " frames)\n";
}

static void testUpdateVersionLogic() {
    assert(UpdateChecker::normalizeVersion("v1.2.3") == "1.2.3");
    assert(UpdateChecker::isNewerVersion("v1.2.0", "1.1.0"));
    assert(UpdateChecker::isNewerVersion("1.1.1", "1.1.0"));
    assert(UpdateChecker::isNewerVersion("2.0.0", "1.9.9"));
    assert(!UpdateChecker::isNewerVersion("1.1.0", "1.1.0"));
    assert(!UpdateChecker::isNewerVersion("1.0.9", "1.1.0"));
    std::cout << "[PASS] UpdateChecker semantic version comparison\n";
}

int main() {
    testRingBuffer();
    testSecurityHelpers();
    testUpdateVersionLogic();
    testEndToEndStreaming();
    std::cout << "ALL SONILINK TESTS PASSED.\n";
    return 0;
}
