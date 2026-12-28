# Sonilink

**"Your Studio. Your Sound. Anywhere."**

Sonilink is an accessible, real-time audio streaming VST3 plugin for **REAPER** on Windows, built specifically with blind and visually impaired musicians in mind. It captures your REAPER Master Track audio transparently (without modifying, delaying, or interrupting playback) and streams it securely over your local Wi-Fi network to a mobile device.

---

## Features

- **Transparent Master Track Passthrough**: Supports 32-bit float and 64-bit double VST3 processing with zero modifications to REAPER's master output.
- **Non-Blocking Audio Thread**: Uses a lock-free SPSC stereo ring buffer (`LockFreeStereoRingBuffer`) so REAPER's audio thread never blocks, allocates, or waits on network I/O.
- **No QR Codes Required — Accessible Pairing First**:
  - **Automatic Local Network Discovery**: UDP broadcast beacon & probe on port `45450` (never broadcasts the pairing code).
  - **Manual 6-Digit Pairing Code**: Cryptographically generated via Windows CNG (`BCryptGenRandom`), selectable/copyable in one click, expires automatically after 5 minutes, and protected against brute-force attempts (lockout after 5 failed attempts).
  - **HMAC-SHA256 Challenge-Response Auth**: Clients authenticate with a fresh nonce before receiving a session token ID. Unauthenticated devices receive no audio.
  - **Local Network Only**: Defaults to accepting only private RFC1918 / loopback / link-local addresses.
- **Multiple Simultaneous Devices**: Streams to up to 8 authenticated devices at once.
- **Configurable Streaming Quality Presets**:
  - `Low Bandwidth` — 24 kHz Mono, 16-bit PCM (~384 kbps)
  - `Standard` — 48 kHz Stereo, 16-bit PCM (Balanced, ~1.5 Mbps, MTU-safe packets)
  - `High Quality Studio` — 48 kHz Stereo, 16-bit PCM (128-frame ultra-low-latency packets)
- **Native Win32 Accessible Interface (NVDA / JAWS / Narrator)**:
  - Uses standard native Win32 controls (no custom-drawn inaccessible canvases) with MSAA/UIA names, descriptions, roles, states, and values.
  - Supports **Windows High Contrast** themes automatically.
  - Live-region status announcements (`EVENT_OBJECT_NAMECHANGE` + `EVENT_OBJECT_LIVEREGIONCHANGED` + UIA `LiveSetting = Polite`) with deduplication so repeated messages are never spammed.
  - Also exposes all parameters as standard VST3 parameters so REAPER/OSARA's generic FX parameter dialog works seamlessly.
- **Non-Conflicting Keyboard Shortcuts** (inside Sonilink plugin window):
  - `Tab` / `Shift+Tab`: Navigate controls in logical order
  - `Alt+S` (or `Ctrl+Alt+S`): Start / Stop Streaming
  - `Alt+C` (or `Ctrl+Alt+C`): Copy Pairing Code
  - `Alt+R` (or `Ctrl+Alt+R`): Regenerate Pairing Code
  - `Alt+Q`: Focus Streaming Quality selector
  - `Alt+K`: Disconnect selected device
  - `Alt+D`: Toggle Automatic Device Discovery
  - `Alt+L`: Toggle Local Network Only security mode

---

## Architecture & Protocol Decision

On a local Wi-Fi network, full WebRTC pulls in hundreds of megabytes of dependencies (`libwebrtc`, STUN/TURN/ICE/DTLS) intended for NAT traversal over the public internet. Instead, **Sonilink Streaming Protocol (SLP v1)** uses:
- **UDP `45450`**: LAN discovery beacon and `SONILINK_DISCOVER` probe.
- **TCP `45451`**: Newline-delimited JSON control, nonce challenge-response pairing (`HMAC-SHA256`), keepalive pings, and disconnect events.
- **UDP `45452`**: Lightweight low-latency audio fan-out with a 20-byte `SLNK` header (`magic`, `tokenId`, `sequence`, `sampleRateHz`, `channels`, `format`, `frameCount`, `flags`) followed by MTU-safe PCM16LE audio payloads.

---

## Project Layout

- `src/common/` — VST3 UIDs, parameter IDs, SLP protocol header & presets, lock-free SPSC ring buffer.
- `src/net/` — Winsock2 + Windows CNG `StreamingServer` (discovery, pairing auth, multi-client UDP fan-out).
- `src/plugin/` — `SingleComponentEffect` VST3 plugin, transparent passthrough processor, and native Win32 accessible view.
- `tests/` — Standalone unit and end-to-end localhost protocol integration tests.
- `android/` — TalkBack-accessible native Android companion app (Java + `AudioTrack` low-latency mode).
- `installer/` — Inno Setup 6 Windows x64 VST3 installer script (`Sonilink.iss`).

---

## Building from Source (Windows)

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

To build the Windows VST3 installer (requires Inno Setup 6):
```powershell
iscc installer\Sonilink.iss
```

---

## Companion Mobile App

- **Android (`android/`)**: Native Android app built with TalkBack accessibility as a first-class feature (`accessibilityHeading`, `accessibilityLiveRegion="polite"`, `announceForAccessibility`, `labelFor`, and clear `contentDescription` on every control). Opens directly to the connection screen with automatic LAN scan, manual IP fallback, and 6-digit pairing code entry.
- **iOS**: An installable `.ipa` cannot be built or signed from Windows; compiling for iOS requires macOS and Xcode. The SLP v1 protocol is plain UDP/TCP JSON + 20-byte binary header, so a SwiftUI companion client can connect directly using `NWListener`/`NWConnection` and `AVAudioEngine`.

---

## Honest Limitations

- Audio transport currently uses uncompressed PCM16LE (with 24 kHz mono downsampling for the *Low Bandwidth* preset) rather than Opus/WebRTC. On typical local Wi-Fi networks this yields ultra-low CPU and zero codec latency (~0.38–1.54 Mbps).
- An iOS app binary cannot be compiled on Windows without macOS/Xcode.
- Automated tests verify ring buffer integrity, crypto helpers, LAN IP filtering, UDP discovery (confirming pairing codes are never leaked), HMAC-SHA256 pairing auth (valid & invalid codes), and real-time UDP audio packet delivery. Manual testing inside REAPER with NVDA and on a physical Android phone with TalkBack is recommended for final UX validation.
