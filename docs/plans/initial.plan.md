# XiaScreen — Comprehensive Architecture, Bandwidth, Android & Agentic Plan

- **Plan ID / Prefix**: `initial`
- **Source Prompt Archive**: [`docs/plans/initial.prompt.txt`](initial.prompt.txt)
- **Repository**: `git@github-hobby:antinormies/XiaScreen.git`
- **Branch**: `feat/initialize`
- **Submodule**: `third_party/scrcpy` → `https://github.com/genymobile/scrcpy.git` (pinned at `v5.1`, commit `3d624f8b`, Apache-2.0)
- **Decision Engine**: **Jev** by TypeSafe AI (`@typesafe-ai/sdk`, TypeScript / Node.js 22+)
- **Core SLA Objective**: Stable, low-latency, fast, lightweight, and affordable physical Android phone → PC (native/OBS) or Browser streaming at a **MINIMUM of 1920×1080 @ 60fps** across **USB cable, Wi-Fi, 4G LTE, and 5G**.

---

## 1. Executive Summary & Architectural Thesis

Achieving a **rock-solid minimum 1080p @ 60fps** stream from a physical Android phone to a PC or web browser—while remaining **fast, lightweight, and nearly $0/month**—cannot be solved cleanly by a single capture or transport path alone:

1. **`scrcpy` (`third_party/scrcpy` v5.1)** is the gold standard for **USB cable and local 5 GHz/6 GHz Wi-Fi**: zero-copy `Surface → MediaCodec` hardware encoding, physical screen-off capture (`--turn-screen-off`), dedicated **1920×1080 virtual displays** (`--new-display=1920x1080`), system-wide audio (`REMOTE_SUBMIX` / `--audio-dup`), and sub-30 ms glass-to-glass latency. However, inspecting `third_party/scrcpy/server/src/main/java/com/genymobile/scrcpy/video/SurfaceEncoder.java` confirms three hard limitations for WAN/cellular streaming:
   - Static startup bitrate (`private final int videoBitRate`, no dynamic congestion-driven `PARAMETER_KEY_VIDEO_BITRATE` updates).
   - Blocking TCP sockets over ADB tunnels (`localabstract` → `adb forward/reverse`), which suffer TCP head-of-line blocking and bufferbloat over lossy 4G/5G links.
   - Requires ADB privileges and lacks native CGNAT traversal (ICE/STUN/TURN).
2. **A standalone Android Kotlin sender (`MediaProjection` + `MediaCodec` + WebRTC)** solves **4G LTE, 5G, and zero-ADB PC-browser streaming**: hardware HEVC/H.264 encoding with real-time dynamic bitrate modulation (`PARAMETER_KEY_VIDEO_BITRATE`), PLI/FIR keyframe recovery, TWCC/GCC congestion control, NACK/FEC packet recovery, and P2P NAT traversal (STUN + free-tier TURN fallback) straight into any browser or OBS Browser Source.
3. **Zero-transcode PC Bridge + WebCodecs Browser Receiver** bridges `scrcpy-server`'s raw 12-byte-framed H.264/H.265/AV1 + Opus stream directly into Chrome/Edge/OBS Browser Source via **WebCodecs (`VideoDecoder`) over WebSocket/WebTransport**—eliminating FFmpeg transcoding overhead and keeping PC CPU usage minimal.
4. **Jev TypeScript (`@typesafe-ai/sdk`) System One Decision Engine** powers XiaScreen's agentic intelligence without slowing down the 16.6 ms video frame hot path: deterministic local code protects per-frame stability, while Jev evaluates structured telemetry, notification privacy risk, OBS scene triggers, and MCP control actions in parallel (`choice`, `score`, `noul`) at ~70–170 ms p50 and **$0.042 per 1M input tokens ($0 output)**.

```mermaid
flowchart LR
    subgraph Phone["Physical Android Phone"]
        direction TB
        A1["Engine A: scrcpy-server v5.1\n(ADB shell / VirtualDisplay 1080p)"]
        A2["Engine B: XiaScreen Android App\n(Kotlin + MediaProjection + MediaCodec)"]
        A3["On-Device Telemetry & Privacy Hooks\n(Thermal, Radio, Pkg, Notifications)"]
    end

    subgraph Transports["Transport Layer (Auto-Selected / Failover)"]
        direction TB
        T1["USB Cable\n(ADB Reverse / USB NCM Tethering)"]
        T2["Local Wi-Fi 5GHz/6GHz\n(ADB TCP / LAN WS / WebRTC)"]
        T3["4G LTE / 5G WAN\n(WebRTC SRTP + ICE/STUN + Free TURN)"]
    end

    subgraph PC["PC Host (Fast & Lightweight)"]
        direction TB
        B1["pc-bridge (Go or Node/TS)\nZero-Transcode Demux & Router"]
        B2["Native Receiver\n(scrcpy SDL2 HWDec / V4L2 / Spout)"]
        B3["Browser / OBS Browser Source\n(WebCodecs VideoDecoder + WebRTC)"]
        B4["decision-engine (TypeScript + Jev)\n@typesafe-ai/sdk + Local MCP Server"]
        B5["OBS Studio\n(Browser Source / Capture + obs-websocket)"]
    end

    A1 --> T1
    A1 --> T2
    A2 --> T1
    A2 --> T2
    A2 --> T3
    A3 --> B4

    T1 --> B1
    T2 --> B1
    T3 --> B3
    T3 --> B1

    B1 --> B2
    B1 --> B3
    B1 <--> B4
    B2 --> B5
    B3 --> B5
    B4 -->|ABR / Failover / Privacy / Control| B1
    B4 -->|Scene & Privacy Overlays| B5
```

---

## 2. Deep Analysis: Screen Copy Internals & `scrcpy v5.1` Submodule Audit

All protocol and encoder observations below are verified directly against `third_party/scrcpy` (`v5.1`, commit `3d624f8b`).

### 2.1 How Android Screen Capture Works (4 Capture Pathways Compared)

| Capture Pathway | Privilege Level | 1080p60 Feasibility | Screen-Off Capture | Virtual 16:9 Display | Audio Capture | Best Use Case |
| --- | --- | --- | --- | --- | --- | --- |
| **`scrcpy-server` (`app_process` via ADB)** | `shell` (no root) | Excellent (zero-copy `Surface → MediaCodec`) | **Yes** (`TYPE_SET_DISPLAY_POWER`) | **Yes** (`--new-display=1920x1080`, `--flex-display`) | Full `REMOTE_SUBMIX` (`output`) or Android 13+ `--audio-dup` | **Primary for USB & Local Wi-Fi** |
| **Android `MediaProjection` API** | Standard app + user consent dialog | Excellent (zero-copy `VirtualDisplay → MediaCodec Surface`) | No (Android 15+ halts projection on lockscreen) | Mirrors full screen or single app (Android 14+) | `AudioPlaybackCapture` (apps can opt out) + Mic | **Primary for 4G/5G WAN & Zero-ADB Browser** |
| **Shizuku / Local Wireless ADB Self-Host** | `shell` via user-paired Wireless ADB | Excellent | Yes | Yes | Full | Optional Power-User Mode (no PC ADB needed) |
| **USB-C DisplayPort Alt Mode + Capture Card** | Hardware video out | Uncompressed 1080p60/4K60 | No | Depends on OEM desktop mode | HDMI embedded | Out of scope as baseline (requires expensive capture card + flagship phone with DP-Alt) |

### 2.2 `scrcpy v5.1` Wire Protocol & Encoder Internals (Verified in Submodule)

From `third_party/scrcpy/doc/develop.md`, `third_party/scrcpy/server/src/main/java/com/genymobile/scrcpy/device/Streamer.java`, and `SurfaceEncoder.java`:

1. **Socket Topology & Role Reversal**:
   - Opens up to 3 dedicated sockets in order: **video**, **audio**, **control**.
   - By default (`adb reverse localabstract:scrcpy_<SCID> tcp:27183`), the PC listens and the phone connects—eliminating startup race conditions. Fallback uses `adb forward` with a 1-byte dummy byte handshake.
   - First socket sends 64-byte device name metadata (unless `send_device_meta=false`).
2. **Stream & Frame Binary Framing (`Streamer.java`)**:
   - **Stream header (4 bytes)**: Big-endian `u32` codec FourCC:
     - Video: `h264` (`0x68323634`), `h265` (`0x68323635`), `av1` (`0x00617631`), `vp8`, `vp9`.
     - Audio: `opus` (`0x6F707573`), `aac`, `flac`, `raw`.
   - **Session packet (12 bytes, video only, MSB=1)**:
     - `[u32 flags (bit 31=1, bit 0=client_resized)][u32 width][u32 height]` — emitted on startup and on every rotation/resize!
   - **Media packet header (12 bytes, MSB=0)**:
     - `u64`: bit 63 = `0` (media), bit 62 = `PACKET_FLAG_CONFIG` (SPS/PPS/VPS/OpusHead), bit 61 = `PACKET_FLAG_KEY_FRAME`, bits 60..0 = `PTS` (µs).
     - `u32`: payload byte length, immediately followed by raw `MediaCodec` encoded bytes.
   - **Zero-Transcode Advantage**: Because `Streamer.java` already strips Android's `AOPUSHDR` wrapper (`fixOpusConfigPacket`) and tags config/keyframe flags per packet, our `pc-bridge` can forward payloads directly into **Browser WebCodecs (`EncodedVideoChunk` / `EncodedAudioChunk`)** or **WebRTC RTP packetizers** with ~0.1 ms CPU overhead and zero re-encoding!
3. **Encoder Flags (`SurfaceEncoder.java`) & Required Streaming Overrides**:
   - `scrcpy` sets `KEY_COLOR_FORMAT=COLOR_FormatSurface`, `KEY_COLOR_RANGE=COLOR_RANGE_LIMITED`, `KEY_PRIORITY=0` (real-time), `KEY_LATENCY=1` (1-frame queue depth), `KEY_REPEAT_PREVIOUS_FRAME_AFTER=100_000` µs (100 ms), and `DEFAULT_I_FRAME_INTERVAL=10` s.
   - **Streaming Tuning Required**:
     - For **USB / OBS / WebCodecs**: override `--video-codec-options=i-frame-interval=2` (or `1` on wireless) and disable B-frames (`max-bframes=0`) where supported so late-joining browser viewers or OBS reconnects lock onto a keyframe within ≤1–2 seconds and never incur B-frame reordering latency.
     - Pass `--max-fps=60` (or `90`/`120` only when explicitly requested) and `--max-size=1920` (or `--new-display=1920x1080/320` for native 16:9 canvas with zero letterboxing).
     - Enable `--hwdec=auto` on native PC (`vaapi` on Linux, `d3d11va` on Windows, `videotoolbox` on macOS) and keep `--video-buffer=0` on USB or `16..33` ms on Wi-Fi (`sc_video_regulator` in `app/src/video_regulator.h`) to smooth micro-jitter without hurting live feel.
4. **Control Protocol (`ControlMessage.java`)**:
   - Exposes 23 binary message types including touch (`TYPE_INJECT_TOUCH_EVENT`), keycode (`TYPE_INJECT_KEYCODE`), text (`TYPE_INJECT_TEXT`), scroll, clipboard sync, display power (`TYPE_SET_DISPLAY_POWER`), app launch (`TYPE_START_APP`), video reset (`TYPE_RESET_VIDEO`), virtual display resize (`TYPE_RESIZE_DISPLAY`), and UHID virtual mouse/keyboard/gamepad (`TYPE_UHID_*`).
   - This directly powers both browser click/touch control and our gated **Agentic MCP Interface**.

### 2.3 Video Codec Selection & Bitrate Budget for Minimum 1080p @ 60fps

At **1920×1080 @ 60fps** (`124.4M pixels/sec`), codec choice directly determines whether 4G/Wi-Fi holds 60fps cleanly without artifacting:

| Codec | Recommended 1080p60 Bitrate (UI/Casual) | Recommended 1080p60 Bitrate (Fast Gaming/FPS) | Encode Latency (Phone HW) | Phone HW Encode Availability | PC / Browser / OBS Decode Support | XiaScreen Role |
| --- | --- | --- | --- | --- | --- | --- |
| **H.264 (AVC High / CBP)** | 6–10 Mbps | 12–20 Mbps | **Lowest (~6–12 ms)** | 100% of Android devices | 100% (Native, WebCodecs, WebRTC, OBS CEF) | **Universal baseline & USB high-bitrate mode** |
| **H.265 (HEVC Main)** | **4–7 Mbps** | **8–12 Mbps** (~35–45% savings vs H.264) | Low (~8–15 ms) | ~95% of Android 10+ devices | Native `scrcpy` HWDec + Chrome/Edge/Safari WebCodecs & WebRTC (HW required) | **Default for Wi-Fi & 4G/5G WAN** (auto-fallback to H.264 if browser/GPU lacks HW HEVC) |
| **AV1** | 3.5–6 Mbps | 6–10 Mbps | Higher (~15–25 ms) | Flagship only (SD 8 Gen 3+, Dimensity 9300+, Tensor G3+) | Modern GPU + Chrome/Firefox WebCodecs | **Optional experimental tier** (only if HW encoder verified & non-software) |

**Audio Budget**: Opus 48 kHz stereo @ **96–128 kbps** (20 ms frames; `<0.13 Mbps`, negligible bandwidth, native in WebCodecs, WebRTC, and `scrcpy`).

**Bitrate Floor Rule for 1080p60 SLA**:
- Below **~4.0 Mbps HEVC** (or **~6.0 Mbps H.264**) during high-motion 1080p60 gaming, macroblocking becomes severe.
- XiaScreen will **never silently drop below 1080p60** unless the user explicitly enables an *Emergency Survival Mode*—instead, it prioritizes switching H.264 → H.265, adjusting GOP/intra-refresh, and failing over transports (e.g., noisy 2.4 GHz Wi-Fi → 5 GHz Wi-Fi or 5G/USB) to **preserve 1080p60**.

---

## 3. Deep Analysis: Phone-to-PC Bandwidth Across USB Cable, Wi-Fi, 4G, and 5G

> **Key Insight**: For phone-to-PC streaming, **Phone Uplink → PC Downlink** carries >99% of traffic (video + audio). PC → Phone control + telemetry needs only **10–50 kbps** (<0.05 Mbps), though it is latency-sensitive.

### 3.1 Master Transport Comparison Matrix (Target: Stable 1080p60)

| Link Type | Real-World Usable Uplink | Typical RTT / Jitter | Packet Loss & NAT | Recommended Protocol | Target 1080p60 Profile | Glass-to-Glass Latency | Reliability for 1080p60 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **USB 2.0 Cable** (most phone USB-C ports) | **280–340 Mbps** | 1–3 ms / <1 ms | ~0%, No NAT | `scrcpy` ADB reverse **OR** USB NCM/RNDIS tethering + WebSocket | H.264 **16–24 Mbps** (or H.265 12–16 Mbps) | **18–35 ms** (native) / 30–45 ms (browser) | **99.9% (Gold Standard)** |
| **USB 3.x Cable** (flagships, 5–10 Gbps) | **2,000+ Mbps** | <1 ms / <0.5 ms | ~0%, No NAT | `scrcpy` ADB reverse / USB NCM | H.264 **24–35 Mbps** (virtually lossless) | **15–30 ms** | **99.95% (Best Possible)** |
| **Wi-Fi 5/6/6E (5 GHz / 6 GHz LAN)** | **250–900 Mbps** (PC on Ethernet!) | 2–8 ms / 1–4 ms | 0.05–0.5%, Local LAN | `scrcpy` TCP (clean LAN) **OR** WebRTC/WebTransport UDP (noisy LAN) | H.265 **10–14 Mbps** (or H.264 14–18 Mbps) | **25–50 ms** | **98% (Excellent if PC is wired)** |
| **Wi-Fi 4/6 (2.4 GHz)** | 20–70 Mbps (bursty) | 8–40 ms / 10–30 ms | 1–5% interference | WebRTC UDP + NACK + ABR | H.265 **6–10 Mbps** | 50–120 ms | **65% (Warn user; avoid for streaming)** |
| **5G (SA / NSA)** | **20–120 Mbps** (carrier-dependent) | 15–35 ms / 5–15 ms | 0.2–2%, **CGNAT** | **WebRTC (SRTP + TWCC + NACK/FEC)** + ICE/STUN/TURN | H.265 **6–12 Mbps** (ABR) | **45–90 ms** | **92% (Very Strong with WebRTC ABR)** |
| **4G LTE** | **5–25 Mbps** (highly variable; cell-edge drops <4 Mbps) | 25–65 ms / 10–35 ms | 0.5–4%, **CGNAT** | **WebRTC (SRTP + TWCC + NACK/FEC)** + ICE/STUN/TURN | H.265 **4.5–9 Mbps** (aggressive ABR) | **65–140 ms** | **75–85% (Viable at 1080p60 in good signal with HEVC + ABR)** |

### 3.2 Engineering Deep-Dive by Transport

#### A. USB Cable (Primary Streamer Recommendation)
- **Myth Debunked**: Even a standard **USB 2.0** cable (480 Mbps raw, ~300 Mbps effective) has **15× more bandwidth** than 1080p60 @ 20 Mbps requires. You do **not** need USB 3.2 or DP-Alt Mode for crisp 1080p60.
- **Two USB Data Paths**:
  1. **ADB Reverse (`scrcpy` default)**: Zero IP setup, works instantly with USB debugging, supports virtual display + screen-off + audio + control.
  2. **USB Tethering (RNDIS / USB NCM)**: Creates a direct point-to-point IPv4/IPv6 network interface (`usb0` / `rndis0`) over USB with ~250–800 Mbps throughput and <1 ms RTT—allowing **Engine B (`MediaProjection` + WebSocket/WebRTC)** to stream 1080p60 to a PC browser over USB **without installing ADB at all**!
- **Power & Thermal Criticality**: Sustained 1080p60 encoding + gaming draws 6–12 W. PC front-panel USB-A ports often supply only 500 mA (2.5 W), draining battery and causing heat. Plan recommends USB-C PD pass-through hub/adapter or `--turn-screen-off` via `scrcpy` to cut thermal load by ~30–40%.

#### B. Wi-Fi (Wireless Freedom at Home/Studio)
- **Avoid Double-Wi-Fi Hops**: If both phone and PC are on Wi-Fi, airtime halves and contention jitter doubles. **PC on Gigabit Ethernet + Phone on 5 GHz/6 GHz Wi-Fi** (or **Phone 5 GHz Hotspot** directly to PC Wi-Fi card) cuts jitter by 50–70%.
- **TCP vs UDP on Wi-Fi**:
  - `scrcpy`'s TCP over ADB works well on clean 5 GHz LANs (with `video-buffer=16..33ms`).
  - On congested apartments/offices, TCP retransmissions trigger **head-of-line blocking** (visible 200–500 ms freezes followed by fast-forward bursts). Engine B (or `pc-bridge` UDP/WebRTC relay) eliminates this via RTP/UDP + selective NACK + TWCC pacing.
- **Channel Width & Power Save**: Android Wi-Fi power-save mode (`WIFI_MODE_FULL_LOW_LATENCY` `WifiLock`, API 29+) **must** be acquired by XiaScreen's Android app to prevent 50–100 ms radio sleep spikes!

#### C. 4G LTE & 5G Cellular (Mobile / Outdoor / Remote PC Streaming)
- **Why Raw `scrcpy` Over 4G/5G Fails**:
  1. **Carrier-Grade NAT (CGNAT)**: Phones on 4G/5G almost never have a routable public IPv4 address.
  2. **TCP Meltdown**: Tunneling TCP (`scrcpy` ADB) inside a TCP VPN or SSH tunnel over cellular packet loss causes exponential backoff and multi-second stalls.
  3. **Static Bitrate**: A fixed 12 Mbps encoder instantly saturates an 8 Mbps LTE uplink, filling carrier buffers (bufferbloat → 1,000+ ms latency!).
- **XiaScreen's 4G/5G 1080p60 Solution**:
  1. **WebRTC Media Transport (UDP/SRTP)**:
     - **ICE + STUN (`stun.cloudflare.com`, free)** establishes direct P2P UDP hole-punching in ~80–85% of networks (**$0 relay cost**).
     - **TURN Relay Fallback (Cloudflare Realtime TURN — 1 TB/month FREE egress, $0.05/GB thereafter)** or optional self-hosted `coturn` / Tailscale DERP handles strict symmetric CGNAT transparently.
  2. **Google Congestion Control (GCC / TWCC) + Live `MediaCodec` Bitrate Modulation**:
     - Receiver reports per-packet arrival timestamps via RTCP Transport-Wide Congestion Control (`TWCC`).
     - Sender adjusts `MediaCodec.setParameters(PARAMETER_KEY_VIDEO_BITRATE)` every 500–1,000 ms smoothly across a 1080p60-preserving HEVC ladder: `12 Mbps → 9.5 → 7.5 → 6.0 → 4.8 Mbps` (with `CBR`/`VBR` guardrails for Android 12+ quality floor behavior).
  3. **Instant Recovery Without Stalling**:
     - Short GOP / periodic intra-refresh (`KEY_I_FRAME_INTERVAL=2`) + immediate `PARAMETER_KEY_REQUEST_SYNC_FRAME` upon RTCP **PLI/FIR** from the PC/browser receiver.
     - Optional **ULPFEC / FlexFEC** (5–10% overhead) when cellular loss exceeds 1.5% and RTT > 45 ms (faster than waiting 2×RTT for NACK retransmit).
  4. **Seamless Link Failover**:
     - App monitors `ConnectivityManager.NetworkCallback` (USB NCM ↔ Wi-Fi 5GHz ↔ 5G/4G) and runs ICE restart seamlessly so switching from Wi-Fi to 5G keeps the OBS feed alive with <1 s interruption (covered by an automatic "Reconnecting" shader/overlay).

---

## 4. PC Native, Browser Receiver & OBS Integration (Fast, Light, Affordable)

To hit **FAST, LIGHT, and AFFORDABLE** on both PC and Browser:

### 4.1 Receiver Modes

| Receiver Mode | Pipeline | Target Latency | PC CPU Usage (1080p60) | OBS Integration | Best For |
| --- | --- | --- | --- | --- | --- |
| **Mode 1: Native `scrcpy` Window / V4L2** | `scrcpy-server` → `scrcpy` C binary (`--hwdec=auto` VAAPI/D3D11VA/VideoToolbox) | **18–35 ms** | **<3% CPU** (GPU zero-copy) | OBS Window Capture, Game Capture, or Linux `--v4l2-sink=/dev/videoX` | Ultra-low-latency USB/LAN pro streaming |
| **Mode 2: Browser WebCodecs (USB/LAN)** | `scrcpy-server` (or Android Engine B) → `pc-bridge` (zero-transcode WS/WebTransport) → Browser `VideoDecoder` → `<canvas>` WebGL2/WebGPU | **25–45 ms** | **3–6% CPU** (GPU decode) | **OBS Browser Source** (`http://localhost:8765/obs?clean=1`) — zero plugin install! | Cross-platform browser + OBS streaming |
| **Mode 3: Browser WebRTC (4G/5G WAN + LAN)** | Android Engine B (WebRTC H.265/H.264 + Opus) → P2P ICE / Cloudflare TURN → Browser `<video>` / WebRTC | **45–110 ms** | **4–8% CPU** (GPU decode) | **OBS Browser Source** (direct URL with room token) or WHEP | Remote 4G/5G streaming + zero-ADB setup |

### 4.2 Why `pc-bridge` Must Be Zero-Transcode
- Never decode and re-encode video on the PC bridge (`ffmpeg -c:v libx264` would add 30–80 ms latency and burn 30–60% CPU).
- `pc-bridge` only parses `scrcpy`'s 12-byte headers (already exact Annex-B NAL units + Opus frames), relays bytes straight to WebSocket/WebTransport clients or packetizes directly into RTP for WebRTC/WHEP, and forwards control messages back to `scrcpy`'s control socket.
- **Implementation Stack Choice**:
  - **Lightweight TypeScript/Node.js (v22/24) OR Go single-binary bridge**:
    - **Recommended for MVP speed + unified stack with Jev**: Start with **TypeScript (Node.js 22+)** for `decision-engine` + signaling/control/WebSocket relay (Node 24 `net.Socket` + `uWebSockets.js`/`ws` handles 20 Mbps = only 2.5 MB/s effortlessly at <2% CPU!), with an optional future **Go (`pion/webrtc`)** sidecar if native WHIP/WHEP SFU or multi-phone fanout is needed later.
    - This keeps the entire PC control + bridge + web + Jev ecosystem in **one language (TypeScript)** + **C (`third_party/scrcpy`)** + **Kotlin (`app/`)** — minimal toolchain friction and lightweight footprint!

### 4.3 Browser Codec Negotiation (Chrome/Edge/Firefox/OBS CEF)
- On browser load, `web-client` probes `VideoDecoder.isConfigSupported()` for:
  1. `hev1.1.6.L120.90` (H.265 Main L4.0 — 1080p60 capable, `hardwareAcceleration: "prefer-hardware"`)
  2. `avc1.64002a` (H.264 High L4.2 — 1080p60 capable, `hardwareAcceleration: "prefer-hardware"`)
  3. `av01.0.08M.08` (AV1 Main L4.0 — optional)
- The browser reports its hardware-verified codec list during handshake so Android/scrcpy immediately selects **HEVC if hardware-decoded on PC**, or **H.264 High** automatically (preventing silent software decode CPU spikes in OBS CEF!).

---

## 5. Android Application Development Architecture (`app/`)

Designed for modern Android (**minSdk 29 / Android 10**, **targetSdk 36/37**, **compileSdk 36/37** matching the local Android SDK and `scrcpy v5.1`).

### 5.1 Dual-Engine Capabilities in One Clean Kotlin App

1. **Companion Mode (Orchestrating `scrcpy` Engine A)**:
   - Guided **Wireless ADB Pairing** (Android 11+ mDNS `_adb-tls-pairing._tcp` & `_adb-tls-connect._tcp` discovery + QR code scanner paired with `pc-bridge`).
   - USB & LAN link readiness checker (detects USB charging-only cable vs data link, USB 2.0/3.0 link, Wi-Fi 2.4 GHz vs 5/6 GHz frequency & link speed).
   - Live **Telemetry Publisher** (lightweight JSON over WebSocket/data channel at 1–2 Hz):
     - Battery % & temperature (`BatteryManager`), `PowerManager.currentThermalStatus` (`THERMAL_STATUS_NONE` → `CRITICAL`).
     - Wi-Fi band, RSSI, link speed (`WifiInfo`); Cellular network type (4G/5G NR), RSRP/SINR (`TelephonyManager` / `SignalStrength`).
     - Active foreground package & sanitized notification events (optional user-opted-in `NotificationListenerService` for Privacy Shield!).
2. **Standalone Sender Mode (Engine B — Zero-ADB & 4G/5G Streaming)**:
   - **Capture Pipeline**:
     - `ForegroundService` with `android:foregroundServiceType="mediaProjection|microphone"` (optional mic) + persistent notification with instant **Pause / Privacy Mask / Stop** quick actions (Android 14/15/16 compliant).
     - `MediaProjection.createVirtualDisplay(...)` locked to 1920×1080 (or aspect-matched 1080p short-edge) feeding directly into `MediaCodec.createInputSurface()` (zero GPU→CPU copy).
     - Hardware encoder configuration:
       - `KEY_COLOR_FORMAT = COLOR_FormatSurface`
       - `KEY_FRAME_RATE = 60`, `KEY_OPERATING_RATE = 60`
       - `KEY_PRIORITY = 0` (real-time), `KEY_LOW_LATENCY = 1` (API 30+), `KEY_LATENCY = 1`
       - `KEY_MAX_B_FRAMES = 0` (API 29+), `KEY_I_FRAME_INTERVAL = 2`
       - Live runtime controls via `MediaCodec.setParameters(...)`: `PARAMETER_KEY_VIDEO_BITRATE` (in **bps**, never kbps!) and `PARAMETER_KEY_REQUEST_SYNC_FRAME`.
   - **Audio Pipeline**:
     - `AudioPlaybackCaptureConfiguration` (internal game/media audio) + optional `VOICE_COMMUNICATION` mic track mixed into 48 kHz stereo PCM → Opus 96–128 kbps.
   - **Network & WebRTC Stack**:
     - `stream-webrtc-android` (maintained prebuilt WebRTC Android AAR) or `libdatachannel` JNI wrapper with custom `VideoEncoder` feeding hardware `MediaCodec` `Surface` directly (avoiding double-encoding!).
     - Acquires `WifiManager.WifiLock(WIFI_MODE_FULL_LOW_LATENCY)` + `PowerManager.PARTIAL_WAKE_LOCK` during active streams; releases cleanly on stop.
   - **Privacy & Thermal Guardrails**:
     - On `MediaProjection` lockscreen halt (Android 15+) or `PrivacyShield` trigger, swaps the VirtualDisplay surface / pushes a clean GPU-rendered **"Stream Paused / Privacy Shield Active"** frame so OBS never freezes on a sensitive frame!
     - `PowerManager.OnThermalStatusChangedListener`: proactively alerts `decision-engine` at `THERMAL_STATUS_MODERATE` before OS throttles GPU/encoder below 60fps.

### 5.2 Android Module & Package Structure (`app/`)

```text
app/src/main/kotlin/com/antinormies/xiascreen/
├── XiaScreenApp.kt
├── ui/
│   ├── theme/                  # Material 3 dark-first streamer UI
│   ├── dashboard/              # Connection mode selector (USB / Wi-Fi / 4G-5G), 1080p60 SLA gauge
│   ├── pairing/                # QR code & mDNS PC-bridge / Wireless ADB pairing
│   ├── settings/               # Codec, bitrate floor, Privacy Shield rules, audio mix
│   └── overlay/                # Optional floating mini-HUD (FPS, Mbps, Temp, Mute/Privacy toggle)
├── capture/
│   ├── ScreenCaptureService.kt # ForegroundService (mediaProjection)
│   ├── SurfaceVideoEncoder.kt  # Hardware MediaCodec H.265/H.264 zero-copy + live ABR
│   ├── AudioCaptureMixer.kt    # AudioPlaybackCapture + Mic -> Opus
│   └── PrivacyFrameRenderer.kt # OpenGL ES blank/blur/BRB placeholder surface
├── transport/
│   ├── WebRtcStreamer.kt       # ICE/STUN/TURN + TWCC + NACK/PLI -> SurfaceVideoEncoder
│   ├── LocalSocketStreamer.kt  # Direct LAN/USB-NCM WebSocket binary streamer
│   └── NetworkMonitor.kt       # ConnectivityManager + WifiLock + 4G/5G/Wi-Fi metrics
├── telemetry/
│   ├── DeviceTelemetryCollector.kt  # Thermal, battery, encoder FPS/drop, radio stats
│   └── PrivacyNotificationListener.kt # Optional opt-in NotificationListenerService (metadata only)
└── data/
    └── StreamProfileRepository.kt   # DataStore preferences & profile presets
```

---

## 6. Agentic Architecture: Jev TypeScript (`@typesafe-ai/sdk`) Decision Engine

XiaScreen implements **agentic ability across two complementary layers**:
1. **Runtime Product Agent (`decision-engine/`)** — powered by **Jev (`@typesafe-ai/sdk`) in TypeScript**, turning XiaScreen into a self-optimizing, privacy-protecting, OBS-aware, MCP-accessible streaming system.
2. **Meta-Agentic Development Workflow** — structured `docs/plans/<prefix>.prompt.txt` → `docs/plans/<prefix>.plan.md` planning, automated verification harnesses, and strict repo guardrails in [`AGENTS.md`](../../AGENTS.md).

### 6.1 Why Jev (`@typesafe-ai/sdk`) Is Ideal Here

Traditional generative LLMs are too slow (800–3,000 ms), too expensive, and prone to malformed JSON for real-time streaming control. **Jev** ("System One" structured decision model by TypeSafe AI) solves all three:

- **Typed Decision Primitives**: `choice()` (enum action + probabilities + confidence), `score()` (calibrated rubric position), and `noul()` (0..1 boolean likelihood).
- **Ultra-Fast**: ~70–170 ms p50 parallel evaluation of multiple questions against a single `state` payload ("pay for the state once").
- **Ultra-Affordable**: **$0.042 per 1M input tokens**, **$0 output tokens**.
  - Example cost: 1,000 decision calls × 400 tokens = 400k tokens = **$0.0168** (~1.7 cents for an entire multi-hour livestream!).
- **Machine Credential Status**: Verified on this host that `TYPESAFE_API_KEY` is provisioned at `/home/dani/.config/opencode/typesafe.env`.
  - **Secret Hygiene Rule**: `decision-engine` reads `process.env.TYPESAFE_API_KEY` at runtime (dev launcher script sources `.env` or `~/.config/opencode/typesafe.env` if env var is absent; secrets are NEVER committed or logged).

### 6.2 Strict Separation: Hot Path (<16.6 ms) vs. Jev Decision Path (~120 ms)

```mermaid
flowchart TD
    subgraph HotPath["Deterministic Local Hot Path (<16.6 ms / Frame — ZERO API Calls)"]
        H1["MediaCodec 1080p60 Encode"]
        H2["RTP/TWCC Pacing & Packet NACK"]
        H3["Hard Privacy Blocklist\n(Banking pkgs, OTP regex, FLAG_SECURE)"]
        H4["Emergency Safety Clamp\n(Socket full / Thermal CRITICAL)"]
    end

    subgraph JevPath["Jev System One Decision Loop (TypeScript @typesafe-ai/sdk, Async ~120ms p50)"]
        J1["Transport & ABR Policy Advisor\n(Every 3-5s or anomaly trigger)"]
        J2["Contextual Privacy Shield Classifier\n(On notification / app switch)"]
        J3["OBS Scene & Stream Copilot\n(On rotation / game / idle / disconnect)"]
        J4["MCP Agentic Control Gatekeeper\n(Before external AI injects touch/keys)"]
    end

    subgraph Fallback["Deterministic Local Fallback (Timeout >400ms / Offline / No Key)"]
        F1["Rule-based Policy Engine\n(Identical TypeScript Return Types)"]
    end

    H1 -->|Aggregated Telemetry Window| J1
    H3 -->|Ambiguous Notification Metadata| J2
    J1 -->|New Bitrate/Codec/Failover Policy| H1
    J2 -->|Mask/Blur/BRB Command| H3
    J1 -.->|Timeout / Offline| F1
    J2 -.->|Timeout / Offline| F1
    J3 -.->|Timeout / Offline| F1
    J4 -.->|Timeout / Offline| F1
```

### 6.3 Core Jev Decision Contracts (TypeScript Design)

#### Decision 1: Adaptive Transport, Codec & Thermal Policy (`decideStreamPolicy`)
Runs on telemetry snapshots (every 3–5 s during wireless/cellular sessions, or immediately on packet-loss/thermal spikes):

```typescript
import { choice, noul, score, TypeSafeClient } from "@typesafe-ai/sdk";

export interface StreamTelemetryState {
  transport: "usb_adb" | "usb_ncm" | "wifi_5ghz" | "wifi_24ghz" | "cellular_5g" | "cellular_4g";
  availableTransports: string[];
  codec: "h264" | "h265" | "av1";
  receiverSupportsHevcHw: boolean;
  targetFps: number;          // minimum 60
  measuredFps: number;
  droppedFramesPct: number;
  bitrateMbps: number;
  estimatedUplinkMbps: number;
  rttMs: number;
  jitterMs: number;
  packetLossPct: number;
  thermalStatus: "none" | "light" | "moderate" | "severe" | "critical";
  batteryPct: number;
  screenPowerOn: boolean;
  sceneMotion: "static" | "moderate" | "high_gaming";
}

export async function decideStreamPolicy(
  client: TypeSafeClient,
  state: StreamTelemetryState
) {
  return client.systemOne({
    state,
    questions: {
      action: choice("Best immediate action to sustain stable 1080p 60fps without stalls?", {
        hold: "Current link, codec, and bitrate are stably holding 1080p60",
        step_up_bitrate: "Headroom exists; safely increase bitrate for sharper quality",
        step_down_bitrate: "Congestion/loss rising; lower bitrate while keeping 1080p60",
        switch_to_hevc: "Switch H.264 -> H.265 to save ~40% bandwidth at 1080p60",
        switch_to_h264: "Fallback to H.264 for lower encode/decode latency or compatibility",
        failover_transport: "Current link cannot sustain 1080p60; switch to a better available transport",
        enable_thermal_mitigation: "Turn off physical display / trim bitrate to prevent thermal 60fps drop",
        request_keyframe_and_buffer: "Transient glitch; request IDR keyframe and widen jitter buffer slightly",
      }),
      stability: score("Rate current 1080p60 stream stability:", [
        "critical",
        "degraded",
        "acceptable",
        "rock_solid",
      ]),
      fpsDropRisk: noul("Is there a high risk of dropping below 60fps within the next 10 seconds if unchanged?"),
      recommendScreenOff: noul("Should physical phone display be turned off to reduce heat and battery drain?"),
    },
  });
}
```

#### Decision 2: Smart Privacy Shield (`decidePrivacyAction`)
Runs when a notification arrives or foreground app switches (only sanitized metadata—package name, app category, redacted preview—after local <1 ms hard-block rules for banking/password/OTP):

```typescript
export async function decidePrivacyAction(
  client: TypeSafeClient,
  event: {
    eventType: "notification" | "app_switch" | "clipboard";
    packageName: string;
    appLabel: string;
    category: string;
    redactedPreview: string; // Digits/tokens pre-masked locally before leaving device!
    streamIsLive: boolean;
    usingVirtualDisplay: boolean;
  }
) {
  return client.systemOne({
    state: event,
    questions: {
      action: choice("What privacy protection should be applied to the live stream?", {
        allow: "Safe public/game/media content; show normally",
        mask_top_banner: "Mask notification banner area briefly (5s)",
        blur_entire_frame: "Temporarily blur video feed until app/popup clears",
        switch_obs_privacy_scene: "Immediately switch OBS to privacy/BRB scene",
      }),
      sensitiveRisk: noul("Could this event expose private messages, personal info, credentials, or work secrets on stream?"),
      severity: score("Rate privacy leak severity if shown live:", ["none", "low", "moderate", "high", "critical"]),
    },
  });
}
```

#### Decision 3: OBS Stream Copilot (`decideObsScene`)
Connects to OBS Studio via `obs-websocket` (built into OBS 28+) to automate scene transitions (`landscape_game`, `portrait_mobile`, `brb_reconnecting`, `privacy_shield`) and mark highlight timestamps on high-action/audio peaks.

#### Decision 4: Gated Local MCP Server for Agentic Phone Control (`decideControlAuthorization`)
Exposes an **opt-in local-only MCP server** (`decision-engine/src/mcp/`) allowing external AI agents (for automated Android QA testing, game/app setup, or stream moderation) to:
- Read current stream telemetry and grab a downscaled JPEG snapshot of the current frame (read-only).
- Request actions via `scrcpy`'s `ControlMessage` channel (`tap`, `swipe`, `type_text`, `launch_app`, `rotate`, `set_display_power`).
- **Safety Gate**: Every mutating MCP tool call passes through Jev (`choice: auto_approve | require_human_confirm | deny`, `noul: isUnsafeOrIrreversible`) plus an explicit **Hardware Kill-Switch** (single button on PC + Android notification immediately revokes all remote/agentic input!).

---

## 7. Affordability & Cost Breakdown (Target: $0/Month Core)

| Component | Solution Chosen | Monthly Cost | Notes |
| --- | --- | --- | --- |
| **Screen Capture & Native PC Client** | `third_party/scrcpy` (Apache-2.0) + Custom Kotlin `app/` | **$0** | 100% open source, zero licensing fees |
| **USB & Local Wi-Fi Transport** | Direct ADB / USB NCM / LAN WebSocket / Local WebRTC | **$0** | Zero cloud servers involved |
| **4G/5G NAT Traversal (P2P ~80–85%)** | Cloudflare STUN (`stun.cloudflare.com`) + Self-hosted/Free Signaling | **$0** | Unlimited free STUN |
| **4G/5G Symmetric CGNAT TURN Relay** | **Cloudflare Realtime TURN Free Tier** | **$0** up to **1 TB/mo** ($0.05/GB after) | 1 TB ≈ **~222 hours/mo** of 10 Mbps HEVC 1080p60 relayed video! |
| **Optional Signaling Server (WAN)** | Cloudflare Worker (Free tier: 100k req/day) or Tailscale private mesh (Free personal tier) | **$0** | Signaling exchanges tiny SDP/ICE JSON only |
| **Jev Decision Engine (`@typesafe-ai/sdk`)** | Pay-as-you-go ($0.042 / 1M input tokens, $0 output) | **~$0.01–$0.20/mo** | Even heavy daily streamers stay well under $1/month; local fallback works at $0 offline |
| **Total Expected Cost** | **Personal / Indie Streamer** | **$0.00 – $0.25 / month** | Zero mandatory subscriptions or cloud GPU transcoding |

---

## 8. Target Repository Architecture

```text
XiaScreen/
├── AGENTS.md                         # Repo rules, prompt/plan workflow, Jev & coding guidelines
├── .gitignore                        # Secret/build/artifact exclusions
├── .gitmodules                       # Submodule definition for third_party/scrcpy
├── docs/
│   └── plans/
│       ├── initial.prompt.txt        # Verbatim initial prompt + follow-up directive
│       └── initial.plan.md           # This comprehensive architecture & implementation plan
├── third_party/
│   └── scrcpy/                       # Git submodule: genymobile/scrcpy v5.1 (READ-ONLY upstream)
├── app/                              # Android Kotlin + Jetpack Compose application (Gradle)
│   ├── build.gradle.kts
│   └── src/{main,test,androidTest}/
├── pc-bridge/                        # TypeScript (Node 22+) PC daemon: scrcpy orchestrator,
│   ├── package.json                  # zero-transcode WS/WebTransport/WebRTC router, OBS WS
│   └── src/
├── decision-engine/                  # TypeScript Jev (@typesafe-ai/sdk) decision policies,
│   ├── package.json                  # deterministic fallbacks, and opt-in local MCP server
│   └── src/
├── web-client/                       # Lightweight browser receiver (WebCodecs + WebRTC +
│   ├── package.json                  # WebGL2/Canvas renderer + OBS Browser Source view)
│   └── src/
└── scripts/                          # Benchmark harness (1080p60 SLA tester), scrcpy builder
```

---

## 9. Phased Implementation Roadmap & Milestones

> **Execution Gate**: No implementation code will be written until this plan (`docs/plans/initial.plan.md`) is reviewed and approved.

### Phase 1: Foundation, `scrcpy` Integration & USB 1080p60 Proof-of-Concept
- **Deliverables**:
  - Build/package script consuming `third_party/scrcpy` (`scrcpy-server` JAR + native `scrcpy` launcher profile presets tuned for 1080p60: `--max-size=1920`, `--max-fps=60`, `--video-codec=h265`/`h264`, `--video-codec-options=i-frame-interval=2`, optional `--new-display=1920x1080`).
  - `pc-bridge` MVP (TypeScript / Node 22+): manages ADB device discovery, pushes/launches `scrcpy-server` v5.1, parses the 12-byte `Streamer.java` session + frame protocol, and broadcasts zero-transcode binary video/audio frames over local WebSocket.
  - `web-client` MVP: minimal zero-dependency WebCodecs (`VideoDecoder` + `AudioDecoder`) Canvas renderer + clean `/obs` mode (no chrome, transparent background, instant reconnect) + FPS/latency/bitrate HUD.
- **Exit Gate**: Verified sustained **1920×1080 @ 60.0 fps** over USB 2.0 cable into both Native `scrcpy` and Chrome / OBS Browser Source with `<45 ms` glass-to-glass latency and `<5%` PC CPU usage.

### Phase 2: Jev TypeScript Decision Engine (`decision-engine/`)
- **Deliverables**:
  - TypeScript strict workspace with `@typesafe-ai/sdk`, env loader (`TYPESAFE_API_KEY`, never logged/committed), 400 ms timeout wrapper, circuit breaker, and deterministic local fallback implementations.
  - Implement and unit-test `decideStreamPolicy`, `decidePrivacyAction`, `decideObsScene`, and `decideControlAuthorization` (with mocked tests + opt-in live Jev smoke test script).
  - Connect `pc-bridge` telemetry loop and `obs-websocket` client to `decision-engine`.
- **Exit Gate**: Unit tests pass 100% offline; live Jev smoke test confirms `<250 ms` p95 decision latency and valid typed responses across all 4 decision schemas.

### Phase 3: Android App (`app/`) — Companion Mode + Wireless Wi-Fi 1080p60
- **Deliverables**:
  - Scaffold Gradle Kotlin + Jetpack Compose Android project (`compileSdk = 36/37`, `minSdk = 29`) following `AGENTS.md`.
  - QR/mDNS pairing with `pc-bridge` + Android 11+ Wireless ADB assistant.
  - `DeviceTelemetryCollector` (thermal status, battery temp, Wi-Fi 5 GHz band/RSSI/speed, cellular RSRP/SINR) streaming live metrics to `decision-engine`.
  - Optional `PrivacyNotificationListener` (local regex/package hard-block + sanitized metadata to Jev Privacy Shield).
- **Exit Gate**: `./gradlew :app:assembleDebug :app:lintDebug :app:testDebugUnitTest` pass cleanly; sustained **1080p @ 60fps** over 5 GHz Wi-Fi (PC on Ethernet) for 30 minutes with `<60 ms` latency and zero thermal crashes.

### Phase 4: Standalone Android Engine B (`MediaProjection` + WebRTC) for 4G/5G & Zero-ADB
- **Deliverables**:
  - `ScreenCaptureService` (`foregroundServiceType="mediaProjection"`) + zero-copy `SurfaceVideoEncoder` (`MediaCodec` HEVC/H.264, `KEY_LOW_LATENCY=1`, `KEY_MAX_B_FRAMES=0`, live `PARAMETER_KEY_VIDEO_BITRATE` + PLI keyframe trigger).
  - `AudioCaptureMixer` (`AudioPlaybackCapture` + optional mic → Opus 128 kbps).
  - WebRTC transport with ICE/STUN (`stun.cloudflare.com`) + Cloudflare Realtime TURN fallback + minimal signaling worker + USB NCM tethering direct mode.
  - Seamless Wi-Fi ↔ 5G/4G link failover & `PrivacyFrameRenderer` GPU placeholder.
- **Exit Gate**: Sustained **1080p @ 60fps** over real 4G/5G cellular link (and emulated 10 Mbps / 1% loss / 45 ms RTT netem profile) straight into PC Chrome and OBS Browser Source with dynamic ABR keeping FPS ≥ 58–60.

### Phase 5: Agentic MCP Server, OBS Polish & Production Hardening
- **Deliverables**:
  - Local-only MCP server (`decision-engine/src/mcp/`) exposing read-only screen snapshot/telemetry + Jev-gated touch/key/app control over `scrcpy`'s `ControlMessage` socket with physical kill-switch.
  - Automated 1080p60 SLA benchmark suite (synthetic 60fps timestamp clock rendered on phone + PC capture OCR/frame-delta latency measurement + `tc netem` 4G/5G/Wi-Fi profiles).
  - Packaging (one-command PC launcher + signed release Android APK guide + OBS setup guide).
- **Exit Gate**: Full automated regression suite green across USB, Wi-Fi, and simulated 4G/5G profiles; end-to-end 60-minute soak test meets SLA.

---

## 10. Verification & 1080p60 SLA Acceptance Matrix

Every streaming phase must pass measurable telemetry targets before release:

| Metric | USB Cable (Engine A) | 5 GHz Wi-Fi LAN (PC Wired) | 5G Cellular (Engine B WebRTC) | 4G LTE (Good Signal, Engine B) |
| --- | --- | --- | --- | --- |
| **Resolution** | ≥ 1920×1080 | ≥ 1920×1080 | ≥ 1920×1080 | ≥ 1920×1080 |
| **Sustained FPS (p50 / p1)** | 60.0 / ≥ 59.0 | 60.0 / ≥ 58.0 | 60.0 / ≥ 57.0 | ≥ 59.0 / ≥ 55.0 |
| **Glass-to-Glass Latency (p95)** | ≤ 40 ms | ≤ 65 ms | ≤ 110 ms | ≤ 150 ms |
| **Frame Drops (30-min soak)** | < 0.1% | < 0.5% | < 1.0% | < 2.0% |
| **Audio/Video Drift** | ≤ 20 ms | ≤ 30 ms | ≤ 40 ms | ≤ 50 ms |
| **PC CPU Usage (Decode + Bridge)** | ≤ 6% | ≤ 8% | ≤ 10% | ≤ 10% |
| **Phone Thermal (30-min soak)** | ≤ `LIGHT` (screen off) | ≤ `MODERATE` | ≤ `MODERATE` | ≤ `MODERATE` |
| **Jev Decision Latency (p95)** | ≤ 250 ms (fallback @ 400 ms) | ≤ 250 ms | ≤ 250 ms | ≤ 250 ms |

**Measurement Tooling (`scripts/bench/`)**:
- On-phone 60 Hz visual frame counter + high-precision timestamp app/overlay.
- PC-side WebCodecs/WebRTC `requestVideoFrameCallback` + RTCP/PTS delta logger outputting JSON/CSV percentiles (`p50`, `p95`, `p99`, `1% low FPS`, bitrate trace).
- Linux `tc qdisc netem` profiles reproducing realistic Wi-Fi interference, 5G handoffs, and 4G LTE uplink throttling (e.g., `8 Mbps` cap, `45 ms ± 15 ms` jitter, `1.5%` loss) during CI/local verification.

---

## 11. Key Technical Risks & Mitigations

| Risk | Impact | Concrete Mitigation |
| --- | --- | --- |
| **Android OEM encoder quirks** (Xiaomi/MIUI, Samsung, MediaTek ignoring `KEY_LOW_LATENCY` or crashing on odd alignments) | Stutter, high latency, or encoder init failure | Honor `VideoCapabilities` width/height alignment (exact 1920×1080 is mod-16 safe on all encoders); expose encoder picker (`--list-encoders`); implement `SurfaceEncoder`-style automatic codec/encoder fallback list (`c2.qti`/`c2.mtk`/`c2.exynos` → default). |
| **Xiaomi / MIUI / HyperOS USB debugging & background service restrictions** | Input injection blocked or foreground service killed | Document/detect "USB Debugging (Security Settings)" toggle in app onboarding; use `FOREGROUND_SERVICE_MEDIA_PROJECTION` + battery optimization exemption prompt; verify `scrcpy` control permission cleanly. |
| **Android 12+ VBR quality floor overriding low bitrates** | Bitrate overshoots 4G uplink cap causing bufferbloat | Use `BITRATE_MODE_CBR` on cellular profiles where encoder supports it; cap frame bursts via WebRTC pacer and enforce strict `PARAMETER_KEY_VIDEO_BITRATE` feedback loop. |
| **OBS Browser Source (CEF) lacking HW HEVC decode on some Linux/Windows setups** | Black screen or 60% CPU software decode | Probe `VideoDecoder.isConfigSupported({ hardwareAcceleration: "prefer-hardware" })` during handshake and seamlessly negotiate H.264 High L4.2 fallback; also provide native `scrcpy` + Linux V4L2 sink option. |
| **Android 15+ halts `MediaProjection` on screen lock** | Sudden black stream in Engine B | Detect `MediaProjection.Callback.onStop()`, immediately trigger Jev OBS copilot → BRB scene + phone alert; recommend Engine A (`scrcpy` virtual display + screen-off) whenever USB or LAN ADB is available. |
| **Jev API network blip / quota / offline LAN usage** | Delayed or missing decision response | Hard 400 ms timeout + exponential circuit breaker + deterministic TypeScript fallback engine; media hot path never blocks on Jev. |
| **Leaking sensitive phone data to Jev API or livestream** | Privacy exposure | Local pre-redaction strips numbers/OTPs/tokens before sending notification metadata to Jev; hard local blocklist masks banking/auth apps in <1 ms without sending their text anywhere; `scrcpy` Virtual Display isolates streamed app completely. |
| **Accidental secret commit (`TYPESAFE_API_KEY`)** | Credential leak | `.gitignore` blocks all `.env` / `*.env` / key files; load exclusively from environment variable (`TYPESAFE_API_KEY`) sourced locally from `~/.config/opencode/typesafe.env`. |

---

## 12. Summary of Recommended Defaults (Ready for Review)

Unless adjusted during your review, implementation will proceed with these defaults:
1. **Default Streaming Profile**: `1920×1080 @ 60fps`, `Opus 128 kbps` stereo audio.
2. **Default Capture Strategy**: **Engine A (`scrcpy v5.1` submodule)** for USB & local Wi-Fi (supporting 1080p Virtual Display + screen-off); **Engine B (Kotlin `MediaProjection` + WebRTC)** for 4G/5G WAN and zero-ADB browser streaming.
3. **Default Codec Policy**: **H.264 @ 16–20 Mbps** on USB; **H.265 (HEVC) @ 8–14 Mbps** on 5 GHz Wi-Fi and **5–10 Mbps ABR** on 4G/5G (auto-falling back to H.264 if PC browser/OBS lacks hardware HEVC decode).
4. **Default PC/Web Stack**: **TypeScript (Node.js 22+)** for `pc-bridge`, `decision-engine` (with **Jev `@typesafe-ai/sdk`**), and `web-client` (WebCodecs + WebRTC + OBS Browser Source), plus native `third_party/scrcpy` for lowest-latency local capture.
5. **Default Relay/Signaling Economics**: Direct P2P via free Cloudflare STUN (`stun.cloudflare.com`) + **Cloudflare Realtime TURN free tier (1 TB/mo)** = **$0/mo** for normal streaming workloads.
6. **Next Step Upon Approval**: Start **Phase 1** on a clean feature branch (or continue on `feat/initialize` per your preference) to build the USB 1080p60 `scrcpy` + `pc-bridge` + WebCodecs Browser/OBS MVP and benchmark it against the Section 10 SLA.
