package com.sonilink.app;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Process;

import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

public class SonilinkClient {

    public static final int DISCOVERY_PORT = 45450;
    public static final int CONTROL_PORT   = 45451;
    public static final int AUDIO_HEADER_BYTES = 20;
    public static final int AUDIO_MAGIC    = 0x4B4E4C53; // "SLNK"

    // Jitter/reorder buffer configuration (power of two)
    private static final int JITTER_SLOTS = 64;
    private static final int JITTER_MASK  = JITTER_SLOTS - 1;
    private static final int TARGET_PREBUFFER_MS = 45;
    private static final int MAX_BUFFERED_PACKETS = 40;

    public static class DiscoveredServer {
        public final String name;
        public final String ip;
        public final int tcpPort;
        public final int sampleRate;

        public DiscoveredServer(String name, String ip, int tcpPort, int sampleRate) {
            this.name = name;
            this.ip = ip;
            this.tcpPort = tcpPort;
            this.sampleRate = sampleRate;
        }

        @Override
        public String toString() {
            return name + " (" + ip + ", " + (sampleRate / 1000) + " kHz)";
        }
    }

    public interface Callback {
        void onStatus(String message);
        void onServersFound(List<DiscoveredServer> servers);
        void onConnected(String serverName, int sampleRate, int channels);
        void onDisconnected(String reason);
    }

    private static final class AudioSlot {
        volatile boolean valid = false;
        int seq = 0;
        int sampleRate = 48000;
        int channels = 2;
        int frames = 0;
        int byteLen = 0;
        byte[] data = new byte[2048];
    }

    private final Context appContext;
    private final Callback callback;
    private volatile boolean connected = false;
    private volatile boolean stopping = false;

    private Socket controlSocket;
    private DatagramSocket audioSocket;
    private WifiManager.WifiLock wifiLock;
    private AudioTrack audioTrack;
    private int currentSampleRate = 48000;
    private int currentChannels = 2;
    private String currentServerName = "";

    private Thread netRxThread;
    private Thread audioOutThread;
    private Thread keepaliveThread;
    private String sessionId = "";
    private int tokenId = 0;

    // Jitter buffer shared between NetRx and AudioOut
    private final AudioSlot[] jitterSlots = new AudioSlot[JITTER_SLOTS];
    private final Object jitterLock = new Object();
    private boolean jitterPrimed = false;
    private int expectedSeq = 0;
    private int latestSeq = 0;
    private boolean seqInitialized = false;
    private int lastValidFrames = 256;
    private int lastValidByteLen = 0;
    private final byte[] lastValidPcm = new byte[2048];
    private int consecutiveLosses = 0;

    public SonilinkClient(Callback callback) {
        this(null, callback);
    }

    public SonilinkClient(Context context, Callback callback) {
        this.appContext = (context != null) ? context.getApplicationContext() : null;
        this.callback = callback;
        for (int i = 0; i < JITTER_SLOTS; i++) {
            jitterSlots[i] = new AudioSlot();
        }
    }

    public boolean isConnected() {
        return connected;
    }

    public void discoverServersAsync() {
        new Thread(() -> {
            Map<String, DiscoveredServer> found = new LinkedHashMap<>();
            DatagramSocket sock = null;
            try {
                sock = new DatagramSocket();
                sock.setBroadcast(true);
                sock.setSoTimeout(350);

                byte[] probe = "SONILINK_DISCOVER".getBytes(StandardCharsets.UTF_8);
                DatagramPacket pkt = new DatagramPacket(
                        probe, probe.length,
                        InetAddress.getByName("255.255.255.255"), DISCOVERY_PORT);
                sock.send(pkt);

                long deadline = System.currentTimeMillis() + 2500;
                byte[] buf = new byte[1024];
                while (System.currentTimeMillis() < deadline) {
                    try {
                        DatagramPacket resp = new DatagramPacket(buf, buf.length);
                        sock.receive(resp);
                        String jsonStr = new String(resp.getData(), 0, resp.getLength(), StandardCharsets.UTF_8);
                        JSONObject obj = new JSONObject(jsonStr);
                        if ("sonilink".equals(obj.optString("service"))) {
                            String name = obj.optString("name", "Sonilink Studio");
                            String ip = obj.optString("ip", resp.getAddress().getHostAddress());
                            int tcpPort = obj.optInt("tcpPort", CONTROL_PORT);
                            int sr = obj.optInt("sampleRate", 48000);
                            found.put(ip + ":" + tcpPort, new DiscoveredServer(name, ip, tcpPort, sr));
                        }
                    } catch (Exception ignored) {
                        // Continue until deadline
                    }
                }
                callback.onServersFound(new ArrayList<>(found.values()));
            } catch (Exception e) {
                callback.onStatus("Discovery failed: " + e.getMessage());
            } finally {
                if (sock != null) sock.close();
            }
        }, "Sonilink-Discover").start();
    }

    public void connectAsync(String host, int tcpPort, String pairingCode) {
        if (connected) return;
        stopping = false;

        new Thread(() -> {
            try {
                callback.onStatus("Connecting to " + host + "...");

                // Open local UDP port for receiving real-time audio packets with enlarged receive buffer
                audioSocket = new DatagramSocket();
                audioSocket.setReceiveBufferSize(262144);
                audioSocket.setTrafficClass(0xB8); // DSCP EF low-latency hint
                audioSocket.setSoTimeout(500);
                int localUdpPort = audioSocket.getLocalPort();

                controlSocket = new Socket();
                controlSocket.setTcpNoDelay(true);
                controlSocket.connect(new InetSocketAddress(host, tcpPort), 5000);
                controlSocket.setSoTimeout(5000);

                BufferedReader reader = new BufferedReader(
                        new InputStreamReader(controlSocket.getInputStream(), StandardCharsets.UTF_8));
                OutputStream writer = controlSocket.getOutputStream();

                String deviceName = Build.MANUFACTURER + " " + Build.MODEL;
                JSONObject hello = new JSONObject();
                hello.put("cmd", "hello");
                hello.put("deviceName", deviceName);
                sendJson(writer, hello);

                String helloRespLine = reader.readLine();
                if (helloRespLine == null) throw new Exception("No response from server");
                JSONObject helloResp = new JSONObject(helloRespLine);
                if (!helloResp.optBoolean("ok", false)) {
                    throw new Exception("Handshake rejected by server");
                }

                String nonce = helloResp.getString("nonce");
                String serverName = helloResp.optString("serverName", host);
                String proof = hmacSha256Hex(pairingCode.trim(), nonce);

                JSONObject pair = new JSONObject();
                pair.put("cmd", "pair");
                pair.put("proof", proof);
                pair.put("deviceName", deviceName);
                pair.put("udpPort", localUdpPort);
                sendJson(writer, pair);

                String pairRespLine = reader.readLine();
                if (pairRespLine == null) throw new Exception("Server closed connection during pairing");
                JSONObject pairResp = new JSONObject(pairRespLine);
                if (!pairResp.optBoolean("ok", false)) {
                    String err = pairResp.optString("error", "pairing_failed");
                    throw new Exception(friendlyError(err));
                }

                sessionId = pairResp.getString("sessionId");
                tokenId = pairResp.getInt("tokenId");
                int sampleRate = pairResp.optInt("sampleRate", 48000);
                int channels = pairResp.optInt("channels", 2);
                currentServerName = serverName;

                acquireWifiLock();
                resetJitterBuffer();
                setupAudioTrack(sampleRate, channels);
                connected = true;

                startNetworkReceiveLoop();
                startAudioPlaybackLoop();
                startKeepaliveLoop(reader, writer);

                callback.onConnected(serverName, sampleRate, channels);
            } catch (Exception e) {
                cleanup();
                callback.onDisconnected("Connection failed: " + e.getMessage());
            }
        }, "Sonilink-Connect").start();
    }

    public void disconnect() {
        if (stopping) return;
        stopping = true;
        connected = false;
        synchronized (jitterLock) {
            jitterLock.notifyAll();
        }

        new Thread(() -> {
            try {
                if (controlSocket != null && !controlSocket.isClosed()) {
                    JSONObject bye = new JSONObject();
                    bye.put("cmd", "disconnect");
                    bye.put("sessionId", sessionId);
                    sendJson(controlSocket.getOutputStream(), bye);
                }
            } catch (Exception ignored) {}
            cleanup();
            callback.onDisconnected("Disconnected");
        }, "Sonilink-Disconnect").start();
    }

    private void acquireWifiLock() {
        if (appContext == null) return;
        try {
            WifiManager wm = (WifiManager) appContext.getSystemService(Context.WIFI_SERVICE);
            if (wm == null) return;
            int mode = (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
                    ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                    : WifiManager.WIFI_MODE_FULL_HIGH_PERF;
            if (wifiLock == null) {
                wifiLock = wm.createWifiLock(mode, "Sonilink:AudioStream");
                wifiLock.setReferenceCounted(false);
            }
            if (!wifiLock.isHeld()) {
                wifiLock.acquire();
            }
        } catch (Exception ignored) {
            // Non-fatal if device restricts WifiLock
        }
    }

    private void releaseWifiLock() {
        try {
            if (wifiLock != null && wifiLock.isHeld()) {
                wifiLock.release();
            }
        } catch (Exception ignored) {}
    }

    private void resetJitterBuffer() {
        synchronized (jitterLock) {
            for (int i = 0; i < JITTER_SLOTS; i++) {
                jitterSlots[i].valid = false;
            }
            jitterPrimed = false;
            seqInitialized = false;
            expectedSeq = 0;
            latestSeq = 0;
            lastValidByteLen = 0;
            consecutiveLosses = 0;
        }
    }

    private synchronized void setupAudioTrack(int sampleRate, int channels) {
        if (audioTrack != null) {
            try {
                audioTrack.stop();
                audioTrack.release();
            } catch (Exception ignored) {}
            audioTrack = null;
        }

        currentSampleRate = sampleRate;
        currentChannels = channels;

        int chMask = (channels == 1)
                ? AudioFormat.CHANNEL_OUT_MONO
                : AudioFormat.CHANNEL_OUT_STEREO;

        int minBuf = AudioTrack.getMinBufferSize(sampleRate, chMask, AudioFormat.ENCODING_PCM_16BIT);
        // Comfortable ~100 ms buffer absorbs Wi-Fi jitter without crackling underruns
        int targetBuf = sampleRate * channels * 2 / 10;
        int bufSize = Math.max(minBuf * 2, targetBuf);

        AudioTrack.Builder builder = new AudioTrack.Builder()
                .setAudioAttributes(new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build())
                .setAudioFormat(new AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(sampleRate)
                        .setChannelMask(chMask)
                        .build())
                .setBufferSizeInBytes(bufSize)
                .setTransferMode(AudioTrack.MODE_STREAM);

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            builder.setPerformanceMode(AudioTrack.PERFORMANCE_MODE_NONE);
        }

        audioTrack = builder.build();
        audioTrack.play();
    }

    private static int seqDiff(int a, int b) {
        return a - b; // Two's complement wrap-safe signed distance
    }

    private void startNetworkReceiveLoop() {
        netRxThread = new Thread(() -> {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO);
            byte[] buf = new byte[4096];
            ByteBuffer bb = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN);

            while (connected && !stopping) {
                try {
                    DatagramPacket pkt = new DatagramPacket(buf, buf.length);
                    audioSocket.receive(pkt);
                    int pktLen = pkt.getLength();
                    if (pktLen <= AUDIO_HEADER_BYTES) continue;

                    bb.position(0);
                    int magic = bb.getInt();
                    int pktToken = bb.getInt();
                    int seq = bb.getInt();
                    int sr = bb.getShort() & 0xFFFF;
                    int ch = bb.get() & 0xFF;
                    int fmt = bb.get() & 0xFF;
                    int frames = bb.getShort() & 0xFFFF;
                    /* int flags = */ bb.getShort();

                    if (magic != AUDIO_MAGIC || pktToken != tokenId || fmt != 1) continue;
                    if (ch != 1 && ch != 2) continue;
                    if (sr < 8000 || sr > 96000) continue;

                    int payloadLen = pktLen - AUDIO_HEADER_BYTES;
                    if (payloadLen <= 0 || payloadLen > 2048) continue;

                    synchronized (jitterLock) {
                        if (!seqInitialized) {
                            seqInitialized = true;
                            expectedSeq = seq;
                            latestSeq = seq;
                        } else {
                            // Ignore ancient duplicate/late packets behind expectedSeq
                            int delta = seqDiff(seq, expectedSeq);
                            if (delta < 0) {
                                // Handle major stream restart/reset (> 200 packets behind)
                                if (delta < -200) {
                                    for (int i = 0; i < JITTER_SLOTS; i++) jitterSlots[i].valid = false;
                                    expectedSeq = seq;
                                    latestSeq = seq;
                                    jitterPrimed = false;
                                } else {
                                    continue;
                                }
                            } else if (delta >= JITTER_SLOTS) {
                                // Big jump forward: advance expectedSeq cleanly
                                for (int i = 0; i < JITTER_SLOTS; i++) jitterSlots[i].valid = false;
                                expectedSeq = seq;
                                latestSeq = seq;
                                jitterPrimed = false;
                            }
                            if (seqDiff(seq, latestSeq) > 0) {
                                latestSeq = seq;
                            }
                        }

                        AudioSlot slot = jitterSlots[seq & JITTER_MASK];
                        if (slot.data.length < payloadLen) {
                            slot.data = new byte[payloadLen];
                        }
                        System.arraycopy(buf, AUDIO_HEADER_BYTES, slot.data, 0, payloadLen);
                        slot.seq = seq;
                        slot.sampleRate = sr;
                        slot.channels = ch;
                        slot.frames = frames;
                        slot.byteLen = payloadLen;
                        slot.valid = true;

                        // If buffer grew too deep (Wi-Fi burst / clock drift), skip oldest packets
                        int buffered = seqDiff(latestSeq, expectedSeq) + 1;
                        if (buffered > MAX_BUFFERED_PACKETS) {
                            int targetBuf = Math.max(4, (TARGET_PREBUFFER_MS * sr) / (Math.max(1, frames) * 1000));
                            int newExpected = latestSeq - targetBuf;
                            while (seqDiff(expectedSeq, newExpected) < 0) {
                                jitterSlots[expectedSeq & JITTER_MASK].valid = false;
                                expectedSeq++;
                            }
                        }

                        jitterLock.notify();
                    }
                } catch (Exception ignored) {
                    // Timeout or socket closed
                }
            }
        }, "Sonilink-NetRx");
        netRxThread.start();
    }

    private void startAudioPlaybackLoop() {
        audioOutThread = new Thread(() -> {
            Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO);
            byte[] outBuf = new byte[2048];
            byte[] plcBuf = new byte[2048];

            while (connected && !stopping) {
                int outLen = 0;
                int outSr = currentSampleRate;
                int outCh = currentChannels;
                boolean hadPacket = false;

                synchronized (jitterLock) {
                    if (!seqInitialized) {
                        try { jitterLock.wait(20); } catch (InterruptedException ignored) {}
                        continue;
                    }

                    int availableSpan = seqDiff(latestSeq, expectedSeq) + 1;
                    int prebufferPkts = Math.max(3,
                            (TARGET_PREBUFFER_MS * currentSampleRate) / (Math.max(64, lastValidFrames) * 1000));

                    if (!jitterPrimed) {
                        if (availableSpan < prebufferPkts) {
                            try { jitterLock.wait(10); } catch (InterruptedException ignored) {}
                            continue;
                        }
                        jitterPrimed = true;
                    }

                    AudioSlot slot = jitterSlots[expectedSeq & JITTER_MASK];
                    if (slot.valid && slot.seq == expectedSeq) {
                        outLen = Math.min(slot.byteLen, outBuf.length);
                        System.arraycopy(slot.data, 0, outBuf, 0, outLen);
                        outSr = slot.sampleRate;
                        outCh = slot.channels;
                        lastValidFrames = slot.frames;
                        lastValidByteLen = outLen;
                        System.arraycopy(outBuf, 0, lastValidPcm, 0, outLen);
                        slot.valid = false;
                        expectedSeq++;
                        consecutiveLosses = 0;
                        hadPacket = true;
                    } else {
                        // Missing packet: wait briefly if it might arrive slightly out of order
                        if (availableSpan < prebufferPkts + 2) {
                            try { jitterLock.wait(4); } catch (InterruptedException ignored) {}
                            slot = jitterSlots[expectedSeq & JITTER_MASK];
                            if (slot.valid && slot.seq == expectedSeq) {
                                outLen = Math.min(slot.byteLen, outBuf.length);
                                System.arraycopy(slot.data, 0, outBuf, 0, outLen);
                                outSr = slot.sampleRate;
                                outCh = slot.channels;
                                lastValidFrames = slot.frames;
                                lastValidByteLen = outLen;
                                System.arraycopy(outBuf, 0, lastValidPcm, 0, outLen);
                                slot.valid = false;
                                expectedSeq++;
                                consecutiveLosses = 0;
                                hadPacket = true;
                            }
                        }

                        if (!hadPacket) {
                            // Packet loss concealment (PLC): smoothly attenuate repeated last packet
                            consecutiveLosses++;
                            if (consecutiveLosses <= 4 && lastValidByteLen > 0) {
                                float gain = Math.max(0.0f, 1.0f - (consecutiveLosses * 0.25f));
                                int sampleCount = lastValidByteLen / 2;
                                for (int i = 0; i < sampleCount; i++) {
                                    int lo = lastValidPcm[i * 2] & 0xFF;
                                    int hi = lastValidPcm[i * 2 + 1];
                                    short s = (short) ((hi << 8) | lo);
                                    short faded = (short) (s * gain);
                                    plcBuf[i * 2] = (byte) (faded & 0xFF);
                                    plcBuf[i * 2 + 1] = (byte) ((faded >> 8) & 0xFF);
                                }
                                outLen = lastValidByteLen;
                                System.arraycopy(plcBuf, 0, outBuf, 0, outLen);
                                expectedSeq++;
                            } else {
                                // Stream stalled: re-prime jitter buffer cleanly
                                jitterPrimed = false;
                                consecutiveLosses = 0;
                                continue;
                            }
                        }
                    }
                }

                if (outLen <= 0) continue;

                // Handle live format changes (e.g. quality preset switched in REAPER)
                if (outSr != currentSampleRate || outCh != currentChannels) {
                    setupAudioTrack(outSr, outCh);
                    final int srFinal = outSr;
                    final int chFinal = outCh;
                    callback.onConnected(currentServerName, srFinal, chFinal);
                }

                AudioTrack track = audioTrack;
                if (track != null) {
                    track.write(outBuf, 0, outLen, AudioTrack.WRITE_BLOCKING);
                }
            }
        }, "Sonilink-AudioOut");
        audioOutThread.start();
    }

    private void startKeepaliveLoop(BufferedReader reader, OutputStream writer) {
        keepaliveThread = new Thread(() -> {
            try {
                while (connected && !stopping) {
                    Thread.sleep(4000);
                    if (!connected || stopping) break;
                    JSONObject ping = new JSONObject();
                    ping.put("cmd", "ping");
                    ping.put("sessionId", sessionId);
                    sendJson(writer, ping);

                    String resp = reader.readLine();
                    if (resp == null) {
                        if (!stopping) {
                            connected = false;
                            cleanup();
                            callback.onDisconnected("Lost connection to studio");
                        }
                        break;
                    }
                    if (resp.contains("\"shutdown\"")) {
                        connected = false;
                        cleanup();
                        callback.onDisconnected("Studio stopped streaming");
                        break;
                    }
                }
            } catch (Exception e) {
                if (!stopping) {
                    connected = false;
                    cleanup();
                    callback.onDisconnected("Connection lost");
                }
            }
        }, "Sonilink-Keepalive");
        keepaliveThread.start();
    }

    private void cleanup() {
        connected = false;
        synchronized (jitterLock) {
            jitterLock.notifyAll();
        }
        try { if (audioSocket != null) { audioSocket.close(); audioSocket = null; } } catch (Exception ignored) {}
        try { if (controlSocket != null) { controlSocket.close(); controlSocket = null; } } catch (Exception ignored) {}
        synchronized (this) {
            try {
                if (audioTrack != null) {
                    audioTrack.stop();
                    audioTrack.release();
                    audioTrack = null;
                }
            } catch (Exception ignored) {}
        }
        releaseWifiLock();
    }

    private static void sendJson(OutputStream out, JSONObject obj) throws Exception {
        byte[] bytes = (obj.toString() + "\n").getBytes(StandardCharsets.UTF_8);
        out.write(bytes);
        out.flush();
    }

    private static String hmacSha256Hex(String key, String message) throws Exception {
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key.getBytes(StandardCharsets.UTF_8), "HmacSHA256"));
        byte[] raw = mac.doFinal(message.getBytes(StandardCharsets.UTF_8));
        StringBuilder sb = new StringBuilder(raw.length * 2);
        for (byte b : raw) {
            sb.append(String.format("%02x", b));
        }
        return sb.toString();
    }

    private static String friendlyError(String code) {
        switch (code) {
            case "invalid_code":  return "Invalid pairing code. Check the 6-digit code in REAPER.";
            case "code_expired":  return "Pairing code expired. Regenerate a new code in REAPER.";
            case "rate_limited":  return "Too many failed attempts. Please wait 30 seconds.";
            case "max_clients":   return "Maximum number of connected devices reached.";
            default:              return code;
        }
    }
}
