package com.sonilink.app;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.Build;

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

    private final Callback callback;
    private volatile boolean connected = false;
    private volatile boolean stopping = false;

    private Socket controlSocket;
    private DatagramSocket audioSocket;
    private AudioTrack audioTrack;
    private Thread audioThread;
    private Thread keepaliveThread;
    private String sessionId = "";
    private int tokenId = 0;

    public SonilinkClient(Callback callback) {
        this.callback = callback;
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

                // Open local UDP port for receiving real-time audio packets
                audioSocket = new DatagramSocket();
                audioSocket.setSoTimeout(500);
                int localUdpPort = audioSocket.getLocalPort();

                controlSocket = new Socket();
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

                setupAudioTrack(sampleRate, channels);
                connected = true;

                startAudioReceiveLoop();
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

    private void setupAudioTrack(int sampleRate, int channels) {
        int chMask = (channels == 1)
                ? AudioFormat.CHANNEL_OUT_MONO
                : AudioFormat.CHANNEL_OUT_STEREO;

        int minBuf = AudioTrack.getMinBufferSize(sampleRate, chMask, AudioFormat.ENCODING_PCM_16BIT);
        int bufSize = Math.max(minBuf, sampleRate * channels * 2 / 25); // ~40 ms low-latency buffer

        audioTrack = new AudioTrack.Builder()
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
                .setTransferMode(AudioTrack.MODE_STREAM)
                .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
                .build();

        audioTrack.play();
    }

    private void startAudioReceiveLoop() {
        audioThread = new Thread(() -> {
            byte[] buf = new byte[4096];
            ByteBuffer bb = ByteBuffer.wrap(buf).order(ByteOrder.LITTLE_ENDIAN);

            while (connected && !stopping) {
                try {
                    DatagramPacket pkt = new DatagramPacket(buf, buf.length);
                    audioSocket.receive(pkt);
                    if (pkt.getLength() <= AUDIO_HEADER_BYTES) continue;

                    bb.position(0);
                    int magic = bb.getInt();
                    int pktToken = bb.getInt();
                    /* int seq = */ bb.getInt();
                    /* int sr = */ bb.getShort();
                    /* int ch = */ bb.get();
                    /* int fmt = */ bb.get();
                    /* int frames = */ bb.getShort();
                    /* int flags = */ bb.getShort();

                    if (magic != AUDIO_MAGIC || pktToken != tokenId) continue;

                    int payloadLen = pkt.getLength() - AUDIO_HEADER_BYTES;
                    if (audioTrack != null && payloadLen > 0) {
                        audioTrack.write(buf, AUDIO_HEADER_BYTES, payloadLen);
                    }
                } catch (Exception ignored) {
                    // Timeout or socket closed
                }
            }
        }, "Sonilink-AudioRx");
        audioThread.setPriority(Thread.MAX_PRIORITY);
        audioThread.start();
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
        try { if (audioSocket != null) { audioSocket.close(); audioSocket = null; } } catch (Exception ignored) {}
        try { if (controlSocket != null) { controlSocket.close(); controlSocket = null; } } catch (Exception ignored) {}
        try {
            if (audioTrack != null) {
                audioTrack.stop();
                audioTrack.release();
                audioTrack = null;
            }
        } catch (Exception ignored) {}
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
