# XiaScreen — Comprehensive Cross-OS C++20, Bandwidth, Android NDK & LLM+Jev Plan

- **Plan ID / Prefix**: `initial` (Revised `v2` — C++20 Cross-OS Low-Level Data Plane & Clarified LLM+Jev Role)
- **Source Prompt Archive**: [`docs/plans/initial.prompt.txt`](initial.prompt.txt)
- **Repository**: `git@github-hobby:antinormies/XiaScreen.git`
- **Unified App / Package ID (Windows, Linux, Android)**: `works.dreamteam.xiascreen` (Windows MSIX/AUMID, Linux FreeDesktop/AppStream/D-Bus/systemd ID, Android `applicationId`/`namespace`/Kotlin package, C++20 root namespace `works::dreamteam::xiascreen`)
- **Branch**: `feat/initialize`
- **Submodule**: `third_party/scrcpy` → `https://github.com/genymobile/scrcpy.git` (pinned at `v5.1`, commit `3d624f8b`, Apache-2.0, **read-only**)
- **Runtime Product Stack**: **Modern C++20** (`core/`, `pc-bridge/`, `app/src/main/cpp/` — **no Rust**), **Kotlin + Jetpack Compose** (`app/` UI/lifecycle), and **minimal TypeScript/WebCodecs** (`web-client/`). **100% local, offline-capable, zero runtime AI API calls.**
- **Dev-Time Agentic Decision Stack**: **Coding LLM + Jev (`@typesafe-ai/sdk`, TypeScript / Node.js 22+)** in `tools/jev-advisor/` — used by the coding LLM as its fast System One decision model during autonomous engineering, architecture, and build/benchmark triage so the user does not need to answer repetitive prompts.
- **Core SLA Objective**: Stable, low-latency, fast, lightweight, and **$0/month** physical Android phone → **Linux or Windows PC** (native/OBS) or Browser streaming at a **MINIMUM of 1920×1080 @ 60fps** (headroom to 1080p120 / 1440p60) across **USB cable, Wi-Fi, 4G LTE, and 5G**.

---

## 1. Executive Summary & Architectural Thesis

Achieving a **rock-solid minimum 1080p @ 60fps** stream from a physical Android phone to **both Linux and Windows PCs** (and OBS / web browsers)—while staying **fast, ultra-lightweight, memory-safe, and $0/month**—requires separating XiaScreen into a **low-level C++20 Media/Transport Data Plane** shared across all three platforms (Linux, Windows, Android NDK) and thin OS-safe platform shims:

1. **Single Native Language (Modern C++20) Across Linux, Windows, and Android NDK**:
   - `core/` compiles the exact same C++20 protocol, lock-free ring buffers, SIMD FEC (AVX2/SSE4.2 on PC ↔ ARM64 NEON on Android), jitter buffer/frame pacer, deterministic ABR, and watchdog reconnect state machine onto **Linux (`g++`/`clang++`), Windows (`MSVC`), and Android NDK (`clang` ARM64)** via CMake.
   - Zero ABI friction with `third_party/scrcpy` (C), FFmpeg (`libavcodec`), `libdatachannel` (C++), `libopus` (C), PipeWire/VA-API/NVDEC/Vulkan (Linux), D3D11VA/DXGI/Spout2/Win32 (Windows), and `AMediaCodec`/`AHardwareBuffer`/`AAudio`/`ADPF` (Android NDK).
2. **Engine A (`scrcpy v5.1` Submodule) + Engine B (Kotlin + C++20 NDK Standalone Sender)**:
   - **`scrcpy` (`third_party/scrcpy` v5.1)** remains the gold standard for **USB cable and clean 5/6 GHz Wi-Fi**: zero-copy `Surface → MediaCodec` hardware encoding, physical screen-off capture (`--turn-screen-off`), dedicated **1920×1080 virtual displays** (`--new-display=1920x1080`), full system audio (`REMOTE_SUBMIX` / `--audio-dup`), and sub-25 ms latency.
   - **Android C++20 NDK Standalone Sender (`MediaProjection` + `AMediaCodec` + `AHardwareBuffer` + `libdatachannel` WebRTC + NEON FEC)** solves **4G LTE, 5G, noisy Wi-Fi, and zero-ADB USB NCM / Browser streaming**: eliminates Java/ART GC micro-stutters, runs dynamic live bitrate modulation (`PARAMETER_KEY_VIDEO_BITRATE`), PLI/FIR instant keyframe recovery, TWCC/GCC congestion control, 0-RTT SIMD FEC, and P2P NAT traversal (STUN + free-tier TURN fallback).
   - **Optional Engine A+ Native Companion (`.so` under ADB `shell`)**: Without editing `third_party/scrcpy`, a sibling native ARM64 companion module can run in `app_process` (`shell` UID) to combine `scrcpy`'s privileged screen-off + Virtual Display + `REMOTE_SUBMIX` capture with native `AMediaCodec` dynamic bitrate + UDP/FEC transport.
3. **Engineered First-Class Stability Parity on BOTH Linux and Windows**:
   - Never breaks Windows USB drivers (standard WHQL ADB + inbox USB NCM by default; raw `libusb`/WinUSB strictly opt-in).
   - Eliminates Windows' 15.6 ms timer judder (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` + MMCSS) alongside Linux `timerfd` + `rtkit`.
   - Unified standalone **C++20 `Asio`** async core (`epoll` on Linux, `IOCP` on Windows) — no split networking engines, <1% PC CPU, zero GC pauses.
   - **Probe-and-Fallback GPU/OBS Pipeline**: Guaranteed universal zero-transcode OBS Browser Source (WebCodecs/WebRTC) & native `scrcpy` baseline on every machine, plus optional zero-copy GPU decode → **PipeWire** (Linux, no fragile `v4l2loopback` kernel module required) and **D3D11VA → Spout2 / DXGI Shared Texture** (Windows, GPU adapter LUID-matched with `DXGI_ERROR_DEVICE_REMOVED` recovery).
4. **Clear Separation: Coding LLM + Jev (`tools/jev-advisor/`) vs. 100% Local XiaScreen Runtime**:
   - **Jev (`@typesafe-ai/sdk` TypeScript)** is strictly a **dev-time / agentic autonomy decision model** invoked by the **coding LLM** to resolve architecture, library, build-failure, and benchmark tradeoffs autonomously without blocking on user input.
   - **XiaScreen itself makes ZERO cloud AI API calls during streaming** — ABR, transport failover, privacy blocklists, and OBS scene triggers execute locally in microseconds inside deterministic C++20 code ($0.00/mo, works air-gapped on LAN/USB).

```mermaid
flowchart LR
    subgraph DevAutonomy["Dev-Time Only (NEVER in XiaScreen Runtime)"]
        direction TB
        LLM["Coding LLM\n(Architecture, C++20/Kotlin Code, Tests)"]
        JEV["tools/jev-advisor (TypeScript)\nJev @typesafe-ai/sdk System One Decisions"]
        LLM <-->|"choice / score / noul"| JEV
    end

    subgraph Phone["Physical Android Phone"]
        direction TB
        A1["Engine A: scrcpy-server v5.1\n(ADB shell / VirtualDisplay 1080p / Screen-Off)"]
        A2["Engine B: XiaScreen App\n(Kotlin Compose UI + C++20 NDK Core)"]
        A3["C++20 NDK Hot Path\n(AMediaCodec + AHardwareBuffer + AAudio + ADPF + NEON FEC)"]
        A2 --> A3
    end

    subgraph Transports["Cross-OS Safe Transports (Auto-Failover)"]
        direction TB
        T1["USB Cable\n(Standard ADB Reverse / Inbox USB NCM)"]
        T2["Local Wi-Fi 5GHz/6GHz\n(ADB TCP / Direct UDP+FEC / Local WebRTC)"]
        T3["4G LTE / 5G WAN\n(libdatachannel WebRTC SRTP + STUN / Free TURN)"]
    end

    subgraph PC["PC Host: Linux AND Windows First-Class Parity"]
        direction TB
        B1["pc-bridge (C++20 + Asio epoll/IOCP + core/)\nZero-Transcode Demux, ABR, Watchdog, AVX2 FEC"]
        B2["Platform Shims\n(Linux: timerfd/rtkit/VA-API/PipeWire)\n(Windows: HiRes Timer/MMCSS/D3D11VA/Spout2)"]
        B3["Universal Receivers\n(scrcpy Native HWDec / web-client WebCodecs+WebRTC)"]
        B4["OBS Studio\n(PipeWire / Spout2 / OBS Browser Source + obs-websocket)"]
        B1 --> B2
        B1 --> B3
        B2 --> B4
        B3 --> B4
    end

    A1 --> T1
    A1 --> T2
    A3 --> T1
    A3 --> T2
    A3 --> T3
    T1 --> B1
    T2 --> B1
    T3 --> B1
    T3 --> B3
```

### 1.1 Clear MVP Goals (`v0.1` — Plug-and-Play 1080p60 PC Listener)

Before building Android NDK, 4G/5G WebRTC, or native PipeWire/Spout2 GPU sinks, **MVP `v0.1`** delivers one focused, immediately usable product that proves **seamless, plug-and-play 1080p60 listening on both Linux and Windows**:

#### A. The 60-Second Plug-and-Play MVP User Flow
1. On **Linux or Windows**, start **`xiascreen`** (a single portable C++20 binary with `web-client` embedded — no Node.js, Python, FFmpeg PATH, or custom WinUSB driver setup required).
2. Open **`http://127.0.0.1:8765`** in a browser — or add **`http://127.0.0.1:8765/obs`** once as an OBS Browser Source (it stays permanently alive even when no phone is connected).
3. **Plug in your Android phone via USB cable** (USB Debugging enabled; **no custom XiaScreen Android APK required yet for MVP**).
4. Within **≤ 3 seconds**, `xiascreen` automatically detects the phone (`adb track-devices`), starts `scrcpy-server v5.1` tuned for **1920×1080 @ 60fps + 48 kHz stereo Opus audio**, and **live 1080p60 video + synced audio appear automatically**.
5. **Unplug and replug the USB cable mid-stream** → OBS/browser stays alive (shows clean Standby/Reconnecting state, no refresh needed) and **auto-resumes 1080p60 video + audio in ≤ 2 seconds**.
6. *(Included MVP convenience)*: Click **"Switch to Wi-Fi"** once while plugged in → `xiascreen` transitions the same ADB session to 5 GHz Wireless ADB so you can unplug and keep listening on LAN.

#### B. Strict MVP Scope Boundary (What Is IN vs. Deferred)

| Explicitly **IN MVP (`v0.1` / Phase 1)** | Explicitly **OUT of MVP (Deferred to Phases 2–5)** |
| --- | --- |
| **`core/` (C++20)**: Zero-copy `scrcpy v5.1` 12-byte video/audio demuxer, `ControlMessage` codec, lock-free SPSC ring buffer, reconnect watchdog state machine, GoogleTest suite. | Custom Android Kotlin + C++20 NDK app (`app/`) — Phases 2–3. |
| **`pc-bridge/` (`xiascreen`, C++20 + standalone `Asio` `epoll`/`IOCP`)**: Passive Always-Listen USB hot-plug (`adb track-devices`), auto-launch `scrcpy-server v5.1`, 1-click USB→LAN Wi-Fi handoff, zero-transcode HTTP/WebSocket server with embedded `web-client`, 250 ms heartbeat watchdog, `--doctor` OS health check. | 4G/5G WAN `libdatachannel` WebRTC + STUN/TURN + SIMD FEC — Phase 3. |
| **Linux + Windows Parity from Day 1**: Single CMake build (`linux-debug` ASan/UBSan + `windows-release` MSVC), dual-OS CI (`ubuntu-latest` + `windows-latest`), Windows high-res timer + Linux `timerfd`, standard OEM ADB (zero WinUSB driver replacement). | Native GPU Zero-Copy OBS sinks (PipeWire / D3D11VA Spout2) & OS System Tray GUI — Phase 4. |
| **`web-client/` (embedded in `xiascreen`)**: WebCodecs (`VideoDecoder` + `AudioDecoder` + Web Audio) viewer with 100 ms HW H.265/H.264 probe, permanent `/obs` clean mode, FPS / latency / bitrate / status HUD, basic mouse/touch click forwarding. | `obs-websocket` auto-scenes, GPU Privacy Shield shader, local QA MCP bridge — Phases 2/4/5. |
| **`tools/jev-advisor/` (dev-only TS CLI)**: `@typesafe-ai/sdk` helper for coding LLM autonomy during development (never compiled into `xiascreen`). | Signed Android release APK & AppImage/Windows installer packaging — Phase 5. |

#### C. Hard Pass/Fail MVP Exit Criteria (All 7 Required to Ship `v0.1`)
1. **Zero-Config Plug-and-Play**: Launch `xiascreen`, open `/obs` (or browser), plug in Android phone → 1080p60 video + synced audio start automatically in **≤ 3 s** with zero IP entry or CLI commands.
2. **Sustained 1080p @ 60fps SLA**: Hold **1920×1080 at ≥ 59.5 fps (1% low)** over USB 2.0 across a **15-minute continuous soak test** with `< 0.1%` dropped frames.
3. **Low Latency & Synced Audio**: Glass-to-glass latency **≤ 45 ms (p95)** in Chrome / OBS Browser Source with 48 kHz stereo Opus audio (`≤ 25 ms` A/V drift).
4. **Lightweight PC Footprint**: `xiascreen` binary runs at **≤ 3% PC CPU** and **< 50 MB RAM** (flat RSS over 15 min, zero leaks under ASan/UBSan).
5. **Unplug/Replug Auto-Recovery**: Unplugging and replugging USB mid-stream resumes 1080p60 video + audio within **≤ 2 s** without refreshing the browser or restarting OBS.
6. **Verified Linux + Windows Build & Tests**: Compiles cleanly with `-Werror` / `/WX` and passes 100% of `ctest` unit/protocol/watchdog tests on **both Linux and Windows (`MSVC`)**, with `--doctor` passing cleanly.
7. **Submodule & Secret Hygiene**: Zero edits inside `third_party/scrcpy/`, zero runtime cloud AI API calls, and zero committed secrets.

---

## 2. Deep Analysis: Screen Copy Internals & `scrcpy v5.1` Submodule Audit

All protocol and encoder observations below are verified directly against `third_party/scrcpy` (`v5.1`, commit `3d624f8b`).

### 2.1 How Android Screen Capture Works (4 Capture Pathways Compared)

| Capture Pathway | Privilege Level | 1080p60 Feasibility | Screen-Off Capture | Virtual 16:9 Display | Audio Capture | XiaScreen Role |
| --- | --- | --- | --- | --- | --- | --- |
| **`scrcpy-server` (`app_process` via ADB)** | `shell` (no root) | Excellent (zero-copy `Surface → MediaCodec`) | **Yes** (`TYPE_SET_DISPLAY_POWER`) | **Yes** (`--new-display=1920x1080`, `--flex-display`) | Full `REMOTE_SUBMIX` (`output`) or Android 13+ `--audio-dup` | **Primary Engine A for USB & Clean Local Wi-Fi** |
| **Android `MediaProjection` + C++20 NDK `AMediaCodec`** | Standard app + user consent dialog | Excellent (zero-copy `VirtualDisplay → AHardwareBuffer → AMediaCodec`) | No (Android 15+ halts projection on lockscreen) | Full screen or single app (Android 14+) | `AudioPlaybackCapture` + NDK `AAudio` MMAP Mic | **Primary Engine B for 4G/5G WAN, Noisy Wi-Fi & Zero-ADB** |
| **Sibling Native ARM64 `.so` under ADB `shell` (Engine A+)** | `shell` (no root; `third_party/scrcpy` untouched) | Excellent (zero-GC C++20 NDK + `shell` capture privileges) | **Yes** | **Yes** | **Yes** | **Phase 4 Upgrade: Brings dynamic ABR + UDP/FEC to Screen-Off VirtualDisplay** |
| **USB Gadget `configfs` UVC/UAC** | Root + custom kernel (`CONFIG_USB_CONFIGFS_F_UVC`) | Hardware UVC webcam emulation | Depends on capture hook | Optional | UAC2 | **Out of baseline scope** (optional future power-user module only; never required) |

### 2.2 `scrcpy v5.1` Wire Protocol & Encoder Internals (Verified in Submodule)

From `third_party/scrcpy/doc/develop.md`, `third_party/scrcpy/server/src/main/java/com/genymobile/scrcpy/device/Streamer.java`, and `SurfaceEncoder.java`:

1. **Socket Topology & Role Reversal**:
   - Opens up to 3 dedicated sockets in order: **video**, **audio**, **control**.
   - Default (`adb reverse localabstract:scrcpy_<SCID> tcp:27183`) lets the PC listen and the phone connect—eliminating startup race conditions and avoiding Windows Firewall inbound LAN prompts. Fallback uses `adb forward` with a 1-byte dummy handshake.
   - First socket sends 64-byte device name metadata (unless `send_device_meta=false`).
2. **Stream & Frame Binary Framing (`Streamer.java`)**:
   - **Stream header (4 bytes)**: Big-endian `u32` codec FourCC:
     - Video: `h264` (`0x68323634`), `h265` (`0x68323635`), `av1` (`0x00617631`), `vp8`, `vp9`.
     - Audio: `opus` (`0x6F707573`), `aac`, `flac`, `raw`.
   - **Session packet (12 bytes, video only, MSB=1)**:
     - `[u32 flags (bit 31=1, bit 0=client_resized)][u32 width][u32 height]` — emitted at startup and on every rotation/resize.
   - **Media packet header (12 bytes, MSB=0)**:
     - `u64`: bit 63 = `0` (media), bit 62 = `PACKET_FLAG_CONFIG` (SPS/PPS/VPS/OpusHead), bit 61 = `PACKET_FLAG_KEY_FRAME`, bits 60..0 = `PTS` (µs).
     - `u32`: payload byte length, immediately followed by raw `MediaCodec` encoded bytes.
   - **Zero-Transcode C++20 Advantage**: Because `Streamer.java` strips Android's `AOPUSHDR` wrapper (`fixOpusConfigPacket`) and tags config/keyframe flags per packet, our C++20 `core/protocol/scrcpy_demuxer.hpp` parses headers directly into `std::span<const std::byte>` views with **zero copies and zero heap allocations**, forwarding payloads straight into GPU HW decoders, WebSocket/WebCodecs clients, or `libdatachannel` RTP packetizers in **<50 µs**.
3. **Hard Limitations of Upstream `SurfaceEncoder.java` for WAN/Cellular**:
   - Static startup bitrate (`private final int videoBitRate`, no live `PARAMETER_KEY_VIDEO_BITRATE` modulation).
   - Blocking TCP sockets over ADB tunnels (TCP head-of-line blocking and bufferbloat over lossy Wi-Fi/4G/5G).
   - Requires ADB privileges and has no ICE/STUN/TURN NAT traversal.
   - These three limits are exactly why XiaScreen pairs `scrcpy` (Engine A) with our C++20 NDK WebRTC/UDP sender (Engine B) and optional Phase 4 native companion (Engine A+).
4. **Required Streaming Overrides for `scrcpy`**:
   - Override `--video-codec-options=i-frame-interval=2` (or `1` on wireless) and disable B-frames (`max-bframes=0`) so browser/OBS reconnects lock onto an IDR frame in ≤1–2 s with zero B-frame reordering delay.
   - Set `--max-fps=60` and `--max-size=1920` (or `--new-display=1920x1080/320` for native 16:9 canvas with zero letterboxing).
   - Enable `--hwdec=auto` on native `scrcpy` (`vaapi`/`vulkan`/`nvdec` on Linux, `d3d11va` on Windows) and `--video-buffer=0` on USB or `16..33` ms on Wi-Fi.
5. **Control Protocol (`ControlMessage.java`)**:
   - Exposes 23 binary message types (`TYPE_INJECT_TOUCH_EVENT`, `TYPE_INJECT_KEYCODE`, `TYPE_INJECT_TEXT`, scroll, clipboard, `TYPE_SET_DISPLAY_POWER`, `TYPE_START_APP`, `TYPE_RESET_VIDEO`, `TYPE_RESIZE_DISPLAY`, `TYPE_UHID_*`), implemented cleanly in `core/protocol/control_codec.hpp`.

### 2.3 Video Codec Selection & Bitrate Budget for Minimum 1080p @ 60fps

At **1920×1080 @ 60fps** (`124.4M pixels/sec`), hardware video ASICs on the phone SoC (Qualcomm Venus/Iris, MediaTek VENC, Exynos MFC, Tensor BigWave) do the actual compression at `<1 W` and `6–12 ms`. Our C++20 code **never replaces video ASICs with CPU encoding**; it feeds and controls them zero-copy.

| Codec | Recommended 1080p60 Bitrate (UI/Casual) | Recommended 1080p60 Bitrate (Fast Gaming/FPS) | Phone HW Encode Latency | Phone HW Availability | Linux & Windows HW Decode Support | XiaScreen Role |
| --- | --- | --- | --- | --- | --- | --- |
| **H.264 (AVC High / CBP)** | 6–10 Mbps | 12–20 Mbps | **Lowest (~6–10 ms)** | 100% of Android devices | 100% (VA-API, NVDEC, D3D11VA, WebCodecs, OBS CEF) | **Universal fallback & USB high-bitrate mode** |
| **H.265 (HEVC Main)** | **4–7 Mbps** | **8–12 Mbps** (~35–45% savings vs H.264) | Low (~8–14 ms) | ~95% of Android 10+ devices | Native Linux VA-API/NVDEC + Windows D3D11VA + Chrome/Edge HW WebCodecs (probe-verified!) | **Default for Wi-Fi & 4G/5G WAN** (auto-falls back to H.264 if 100 ms HW probe fails) |
| **AV1** | 3.5–6 Mbps | 6–10 Mbps | Higher (~15–25 ms) | Flagship only (SD 8 Gen 3+, Dimensity 9300+, Tensor G3+) | Newer Intel Arc / RTX 40+ / RX 7000+ only | **Optional experimental tier** (only if HW encode & HW decode both pass probe) |

**Audio Budget**: Opus 48 kHz stereo @ **96–128 kbps** (10–20 ms frames; `<0.13 Mbps`), encoded via `libopus` (ARM64 NEON) on Engine B or `scrcpy` Opus on Engine A.

**1080p60 SLA Floor Rule**:
- XiaScreen **never silently drops below 1920×1080 @ 60fps** unless the user explicitly enables *Emergency Survival Mode*. Under congestion, our deterministic C++20 ABR prioritizes H.264 → H.265 negotiation, intra-refresh/GOP tuning, SIMD FEC protection, and transport failover (noisy 2.4 GHz Wi-Fi → 5 GHz Wi-Fi / 5G / USB) to **preserve 1080p60**.

---

## 3. Deep Analysis: Phone-to-PC Bandwidth Across USB Cable, Wi-Fi, 4G, and 5G

> **Key Insight**: Phone Uplink → PC Downlink carries >99% of bandwidth (video + audio). PC → Phone control + telemetry needs only **10–50 kbps** (`<0.05 Mbps`), though it is latency-sensitive.

### 3.1 Master Transport Comparison Matrix (Target: Stable 1080p60)

| Link Type | Real-World Usable Uplink | Typical RTT / Jitter | Packet Loss & NAT | Recommended Protocol | Target 1080p60 Profile | Glass-to-Glass Latency (Native / Browser) | Reliability for 1080p60 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **USB 2.0 Cable** (most phone USB-C ports) | **280–340 Mbps** | 1–3 ms / <1 ms | ~0%, No NAT | Standard ADB Reverse (`scrcpy`) **OR** Inbox USB NCM + Direct UDP/WS | H.264 **16–24 Mbps** (or H.265 12–16 Mbps) | **16–28 ms** (native) / 28–42 ms (browser) | **99.9% (Gold Standard)** |
| **USB 3.x Cable** (flagships, 5–10 Gbps) | **2,000+ Mbps** | <1 ms / <0.5 ms | ~0%, No NAT | Standard ADB Reverse / Inbox USB NCM | H.264 **24–35 Mbps** (virtually lossless) | **14–24 ms** (native) / 26–38 ms (browser) | **99.95% (Best Possible)** |
| **Wi-Fi 5/6/6E (5 GHz / 6 GHz LAN)** | **250–900 Mbps** (PC on Ethernet!) | 2–8 ms / 1–4 ms | 0.05–0.5%, Local LAN | `scrcpy` TCP (clean LAN) **OR** C++20 UDP + SIMD FEC / Local WebRTC (noisy LAN) | H.265 **10–14 Mbps** (or H.264 14–18 Mbps) | **22–45 ms** | **98% (Excellent if PC is wired)** |
| **Wi-Fi 4/6 (2.4 GHz)** | 20–70 Mbps (bursty) | 8–40 ms / 10–30 ms | 1–5% interference | WebRTC UDP + NACK + SIMD FEC + ABR | H.265 **6–10 Mbps** | 45–110 ms | **65% (Warn user; prefer 5 GHz/USB)** |
| **5G (SA / NSA)** | **20–120 Mbps** (carrier-dependent) | 15–35 ms / 5–15 ms | 0.2–2%, **CGNAT** | **`libdatachannel` WebRTC (SRTP + TWCC + NACK + SIMD FEC)** + ICE/STUN/TURN | H.265 **6–12 Mbps** (ABR) | **40–85 ms** | **92% (Very Strong with ABR + FEC)** |
| **4G LTE** | **5–25 Mbps** (cell-edge drops <4 Mbps) | 25–65 ms / 10–35 ms | 0.5–4%, **CGNAT** | **`libdatachannel` WebRTC (SRTP + TWCC + NACK + SIMD FEC)** + ICE/STUN/TURN | H.265 **4.5–9 Mbps** (aggressive ABR + FEC) | **60–130 ms** | **78–88% (Viable at 1080p60 in good signal with HEVC + ABR + FEC)** |

### 3.2 Engineering Deep-Dive by Transport

#### A. USB Cable (Linux & Windows Safe Strategy)
- **USB 2.0 Is Already 15× Faster Than 1080p60**: Standard USB 2.0 (~300 Mbps usable) easily carries 20–24 Mbps H.264 with headroom to spare.
- **Cross-OS Safe Default Paths**:
  1. **Standard ADB Reverse (`scrcpy` Engine A)**: Uses OEM-signed WHQL USB drivers on Windows and standard `udev` rules on Linux—zero custom WinUSB driver installation or conflicts.
  2. **USB NCM Tethering (Zero-ADB Engine B)**: Both modern Linux (`cdc_ncm`, kernel ≥4.19) and Windows 10/11 (`usbncm.sys`) ship inbox USB NCM drivers—far cleaner and more stable than legacy RNDIS—providing a direct point-to-point IP link (`<1 ms` RTT, 250–800 Mbps) straight into `pc-bridge`.
  3. **Optional Power-User Only (`libusb-1.0` Direct Bulk / AOAv2)**: Strictly behind an opt-in flag (`--usb-raw`, Linux first) so normal Windows users never suffer WinUSB driver wars or Windows Update resets.
- **Thermal & Power**: Sustained 1080p60 encoding + gaming draws 6–12 W. Recommend powered USB-C PD pass-through + `--turn-screen-off` via Engine A (cuts phone thermal load ~30–40%).

#### B. Wi-Fi (Home / Studio Wireless)
- **Wired PC Rule**: PC on Gigabit Ethernet + Phone on 5 GHz/6 GHz Wi-Fi (or Phone 5 GHz Hotspot directly to PC) eliminates double-Wi-Fi airtime contention and cuts jitter 50–70%.
- **Eliminating TCP Head-of-Line Stalls**: Clean 5 GHz LANs run `scrcpy` TCP smoothly (`video-buffer=16..33ms`). On congested apartments/offices, Engine B (or Phase 4 Engine A+) switches to UDP/WebRTC + 0-RTT SIMD FEC + TWCC pacing, eliminating 200–500 ms TCP freeze-and-burst artifacts.
- **Android Wi-Fi Radio Lock**: Always acquire `WifiLock(WIFI_MODE_FULL_LOW_LATENCY)` (API 29+) during streaming to prevent 50–100 ms Android Wi-Fi power-save sleep spikes.

#### C. 4G LTE & 5G Cellular (Outdoor / Remote PC Streaming)
- **NAT Traversal**: `libdatachannel` (pure C++ WebRTC/ICE/DTLS/SRTP) + free Cloudflare STUN (`stun.cloudflare.com`, ~80–85% direct P2P at **$0**) + **Cloudflare Realtime TURN free tier** (**1 TB/month free egress** ≈ 222 hours of 10 Mbps HEVC 1080p60) or self-hosted `coturn` / Tailscale DERP for strict symmetric CGNAT.
- **Deterministic C++20 ABR + 0-RTT SIMD FEC**:
  - Receiver reports TWCC arrival deltas; our C++20 `core/abr/abr_controller.hpp` modulates `AMediaCodec` `PARAMETER_KEY_VIDEO_BITRATE` (in **bps**) smoothly every 500 ms across a 1080p60 HEVC ladder (`12 → 9.5 → 7.5 → 6.0 → 4.8 Mbps`) with CBR/VBR guardrails.
  - **SIMD Reed-Solomon / XOR FEC (`core/fec/`)**: Compiled with **ARM64 NEON** on Android and **AVX2/SSE4.2** on x86-64 PC (scalar fallback). Adds adaptive 5–12% parity when loss >1% and RTT >40 ms, recovering lost cellular packets in **0 RTT** (faster than waiting 2×RTT for NACK!).
  - **Instant Recovery & Link Failover**: Short GOP (`i-frame-interval=2`) + instant `PARAMETER_KEY_REQUEST_SYNC_FRAME` on RTCP PLI/FIR; `ConnectivityManager.NetworkCallback` triggers ICE restart across USB NCM ↔ Wi-Fi ↔ 5G/4G with `<1 s` seamless handoff while `pc-bridge` displays a clean Reconnecting shader in OBS.

---

## 4. Cross-OS Low-Level C++20 Architecture: Solving Linux & Windows Stability Parity

Most low-level streaming apps break on either Linux or Windows because OS-specific driver, timer, socket, and GPU code leaks into the core. XiaScreen prevents this by putting **85–90% of the codebase in portable, sanitizer-verified C++20 (`core/` + `pc-bridge/` common)** and isolating every OS quirk behind thin, fallback-safe platform shims.

### 4.1 The 5 Linux vs. Windows Failure Modes & Concrete Engineering Fixes

| Failure Domain | What Breaks on Linux | What Breaks on Windows | XiaScreen C++20 Solution (Both OSes) |
| --- | --- | --- | --- |
| **1. USB Drivers & Power Suspend** | Missing `udev` rules (`EACCES`), laptop USB autosuspend, `ModemManager`/`gvfs-mtp` claiming the device mid-handshake. | Raw `libusb`/WinUSB fights OEM ADB/MTP drivers and breaks after Windows Update; **USB Selective Suspend** stalls streams for 1–3 s. | Default to **standard ADB reverse** + **inbox USB NCM** (`cdc_ncm` / `usbncm.sys`)—zero custom Windows drivers! Keep raw `libusb` strictly opt-in. Run a **250 ms heartbeat watchdog** in `core/` that holds a clean OBS frame and auto-rebinds USB in `<500 ms` (or fails over to Wi-Fi/5G). Ship a Linux `udev` + autosuspend doctor script and a Windows power-plan/USB-suspend check in `pc-bridge --doctor`. |
| **2. Async Networking & Memory Safety** | Maintaining separate raw `io_uring` (Linux) and raw `IOCP` (Windows) engines creates divergent race-condition bugs. | Raw C/C++ buffer mismanagement, thread races, and socket handle leaks under reconnect churn. | Single **C++20 standalone `Asio`** async engine mapping natively to **`epoll` (Linux)** and **`IOCP` (Windows)** (<1% CPU at 20 Mbps, zero GC). Strict C++20 RAII (`std::unique_ptr` custom deleters, `ComPtr`, `std::span`, `std::jthread`), `-Wall -Wextra -Werror` / `/W4 /WX`, plus **ASan + UBSan + TSan** in Linux CI and **ASan + MSVC analysis** in Windows CI. |
| **3. OS Timer Granularity & Scheduler Starvation** | Laptop power profiles (`power-profiles-daemon`) and CFS/EEVDF timer slack delay frame wakeups by 5–10 ms under load. | Default Windows timer resolution is **15.6 ms** (almost an entire 60fps frame!), causing 45–55fps micro-judder; Windows Firewall blocks inbound LAN UDP on Public profiles. | **Linux (`platform/linux/timing.cpp`)**: `CLOCK_MONOTONIC` `timerfd` + `prctl(PR_SET_TIMERSLACK, 100_000)` + user-space `rtkit` priority (no root). **Windows (`platform/windows/timing.cpp`)**: `CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)` (sub-ms without global battery drain) + **MMCSS** (`AvSetMmThreadCharacteristicsW("Games" / "Pro Audio")`) + `SetThreadExecutionState`. Default reverse/outbound sockets + `127.0.0.1` OBS bind avoid Windows Firewall blocks. |
| **4. GPU Hardware Decode & OBS Capture** | Intel/AMD (**VA-API / Vulkan**) vs NVIDIA (**NVDEC**); X11 vs Wayland; `v4l2loopback` kernel modules break on kernel upgrades. | Multi-GPU Optimus laptops (`DXGI` iGPU vs dGPU mismatch → black screen in OBS); GPU TDR resets (`DXGI_ERROR_DEVICE_REMOVED`) when games alt-tab/crash. | **100 ms Startup HW Probe** tests HEVC HW decode before streaming and auto-negotiates H.264 HW if unsupported. **Universal Baseline** (WebCodecs/OBS Browser Source + `scrcpy --hwdec=auto`) works identically everywhere. **Optional Native Zero-Copy Sinks**: Linux **VA-API/NVDEC/Vulkan → PipeWire** (`libpipewire-0.3`, native OBS 28+, zero kernel modules); Windows **D3D11VA** bound to OBS's GPU adapter **LUID → Spout2 / DXGI Shared Texture** with automatic `DXGI_ERROR_DEVICE_REMOVED` recreate + fallback to WebCodecs. |
| **5. Android-Side Jitter (Impacts Both OSes)** | Java/ART GC pauses and `AudioRecord` buffering produce bursty frame intervals regardless of PC OS. | Same bursts trigger Windows D3D/CEF jitter buffers to drop frames. | Moving Android Engine B's hot path into **C++20 NDK** (`AMediaCodec`, `AHardwareBuffer`, `AAudio` MMAP, `ADPF`, NEON FEC) delivers smooth, GC-free 16.67 ms pacing to **both Linux and Windows** hosts identically. |

### 4.2 PC Receiver & OBS Output Modes (`pc-bridge/` + `web-client/`)

| Receiver Mode | Pipeline | Target Glass-to-Glass Latency | PC CPU (1080p60) | Linux & Windows OBS Integration | Status / Tier |
| --- | --- | --- | --- | --- | --- |
| **Mode 1: Native `scrcpy` Window** | `scrcpy-server` → `third_party/scrcpy` C binary (`--hwdec=auto`) | **18–32 ms** | **<3% CPU** | OBS Window / Game / PipeWire capture | **Phase 1 Baseline (Linux + Windows)** |
| **Mode 2: Browser / OBS Browser Source (Zero-Transcode)** | `scrcpy-server` or Engine B → C++20 `pc-bridge` (WS/WebRTC, zero transcode) → `web-client` (`VideoDecoder` WebCodecs / WebRTC) → WebGL2/Canvas | **24–42 ms** (USB/LAN) / **45–105 ms** (4G/5G) | **3–6% CPU** | **OBS Browser Source** (`http://127.0.0.1:8765/obs?clean=1`) — zero plugin install, Wayland/X11/Optimus-safe! | **Phase 1 Baseline (Linux + Windows)** |
| **Mode 3: C++20 Native Zero-Copy GPU → OBS Sink** | C++20 `pc-bridge` → HW Decode (Linux: VA-API/NVDEC/Vulkan → **PipeWire**; Windows: LUID-matched D3D11VA → **Spout2/DXGI**) | **15–24 ms** (USB) / **22–38 ms** (5 GHz LAN) | **<1.5% CPU** | Direct **PipeWire** source (Linux OBS 28+) or **Spout2** source (Windows OBS) — zero browser/CEF overhead! | **Phase 4 Native Pro Tier (with auto-fallback to Mode 2)** |

### 4.3 Local OBS Scene Automation & Privacy Guard (100% Local C++20)
- `pc-bridge` includes a lightweight built-in **`obs-websocket` (v5, OBS 28+) C++20 client** driven by deterministic local state transitions (zero cloud API needed):
  - Phone rotation (`SessionPacket` width/height flip) → auto-switch OBS scene (`landscape_game` ↔ `portrait_mobile`).
  - USB disconnect / ICE restart → instant `brb_reconnecting` overlay or clean held shader frame.
  - Local Privacy Guard trigger (banking/password/OTP package or user quick-tile) → instant GPU blur/mask on phone AND optional OBS `privacy_shield` scene switch.

### 4.4 Plug-and-Play "Always-Listening" PC Experience (Linux & Windows)

To make XiaScreen genuinely effortless—**no IP typing, no CLI flags, no driver installers, no re-adding OBS sources**—`pc-bridge` ships as a **single self-contained portable binary** (`xiascreen` on Linux, `xiascreen.exe` on Windows) with the `web-client` assets embedded directly in the binary and a passive **Always-Listen** daemon/tray mode:

1. **Zero-Config Triple-Path Auto-Listener (Always On)**:
   - **USB Hot-Plug Auto-Start**: Continuously watches for Android devices (ADB hot-plug socket + OS network interface events for inbox USB NCM). Plug in the cable → PC automatically launches/attaches the 1080p60 video + audio stream in **~1–2 seconds** with zero clicks. Unplug and replug → automatically resumes.
   - **Zero-IP LAN Auto-Discovery (mDNS / DNS-SD)**: PC advertises `_xiascreen._tcp.local.` using native OS discovery (Avahi/mDNS on Linux, native Windows 10/11 DNS-SD — no Bonjour install). On Wi-Fi, the Android app immediately displays available PCs by hostname (*"Dani's Linux PC"*, *"Dani's Windows PC"*) for **1-tap Connect** (or auto-connect to trusted PCs).
   - **1-Time Paired 4G/5G Instant Wake**: Scan a QR code once to exchange a persistent Ed25519 device trust key + room token. Afterwards, tapping **"Start Stream"** on 4G/5G wakes the listening PC over WebRTC (STUN / free TURN) with zero manual codes or logins.
2. **Permanent, Never-Dying Viewer & OBS Output (Video + Audio)**:
   - **Always-Alive OBS Endpoint**: `http://127.0.0.1:8765/obs` (plus native PipeWire on Linux / Spout2 on Windows in Phase 4) stays mounted permanently. When idle or switching networks, it outputs a clean transparent/standby frame; the instant a phone connects, **1080p60 video + synced stereo Opus audio** appears seamlessly.
   - **Instant Native Audio/Video Listen Window**: Optional single-toggle desktop preview window plays synced low-latency audio straight to PC speakers/headphones (Linux PipeWire/ALSA, Windows WASAPI) so you can watch and listen without even opening OBS or a browser.
   - **Silent Live Transport Hot-Swap**: Plugging in a USB cable during a Wi-Fi/5G session silently upgrades the stream to USB; unplugging mid-stream falls back to Wi-Fi/5G in `<1 s` without closing the viewer or freezing OBS.
3. **True Zero-Install Packaging on Both OSes (Unified ID: `works.dreamteam.xiascreen`)**:
   - **Windows**: Portable `xiascreen.exe` with `AppUserModelID` / MSIX Package Identity `works.dreamteam.xiascreen` and config under `%LOCALAPPDATA%\works.dreamteam.xiascreen\` (bundles `pc-bridge`, embedded `web-client`, and companion `scrcpy-server`/platform-tools option — **no Node.js, no Python, no FFmpeg PATH setup, no Zadig/WinUSB driver hacks**). Double-click to run in the Windows System Tray (optional "Start with Windows").
   - **Linux**: Portable single binary / AppImage with FreeDesktop/AppStream/D-Bus ID `works.dreamteam.xiascreen`, optional `systemd --user` unit `works.dreamteam.xiascreen.service`, config under `~/.config/works.dreamteam.xiascreen/`, embedded `web-client`, and a 1-command `--setup` helper for `udev` permissions if needed.

### 4.5 Verified Host Build Capabilities (Confirmed on Current Dev Machine)
- **C++20 Compilers & Build**: `g++ 16.2.1`, `clang++ 23.1.5`, `cmake 4.5.1` (plus Android SDK CMake `3.31.6`/`4.1.2` with `ninja`).
- **Installed Native Linux Libraries**: `libavcodec`/`libavformat`/`libavutil`, `libpipewire-0.3`, `libva` (`drm`/`wayland`/`x11`), `libdrm`, `vulkan`, `libusb-1.0`, `opus`, `openssl`, `sdl2`/`sdl3`.
- **Android SDK & NDK**: Platforms `android-36`..`android-37.1`, Build-Tools `36.0.0`..`37.0.0`, NDK **`27.2.12479018`**, **`28.2.13676358`**, **`29.0.14206865`**.
- **Dev Tooling (Jev Advisor & Web)**: Node.js `v24.22.0`, `npm`, and `~/.config/opencode/typesafe.env` verified present.

---

## 5. Android Application Architecture (`app/` — Kotlin Compose UI + C++20 NDK Core)

Targets modern Android (**`applicationId = "works.dreamteam.xiascreen"`**, **`namespace = "works.dreamteam.xiascreen"`**, **`minSdk = 29` / Android 10**, **`compileSdk = 36/37`**, **`targetSdk = 36/37`**, **NDK 28/29** via CMake linking `core/`).

### 5.1 Clean Separation: Kotlin Lifecycle/UI vs. C++20 NDK Media Hot Path

1. **Kotlin + Jetpack Compose Shell (`app/src/main/kotlin/works/dreamteam/xiascreen/`)**:
   - **Companion Mode (Engine A)**: Guided Wireless ADB pairing (Android 11+ mDNS `_adb-tls-pairing._tcp` / `_adb-tls-connect._tcp` + QR scan), USB cable speed/data detector, Wi-Fi 2.4 vs 5/6 GHz warning, and link diagnostics.
   - **Standalone Sender Lifecycle (Engine B)**: `ForegroundService` (`android:foregroundServiceType="mediaProjection|microphone"`) with instant notification actions (**Pause / Privacy Mask / Stop**), Android 14/15/16 compliant.
   - **Network & Local Privacy Monitors**: `ConnectivityManager.NetworkCallback` (USB NCM ↔ Wi-Fi ↔ 5G/4G), `WifiLock(WIFI_MODE_FULL_LOW_LATENCY)`, `PARTIAL_WAKE_LOCK`, and optional opt-in `NotificationListenerService` feeding **only local package/regex rules** (never sends notification content to any external cloud!).
2. **C++20 Android NDK Hot Path (`app/src/main/cpp/`, linked to `core/`)**:
   - **Zero-Copy Video Pipeline (`ndk_video_encoder.cpp`)**:
     - `MediaProjection.createVirtualDisplay(...)` renders straight into an `ANativeWindow` surface backed by `AHardwareBuffer` / EGLImage → optional **<0.5 ms OpenGL ES 3.0 GPU Privacy Shader** (blur/top-banner mask/BRB card) → **`AMediaCodec` (`libmediandk.so`)** input surface.
     - Zero GPU→CPU copies, zero Java `ByteBuffer` copies, zero ART GC pauses!
     - Encoder flags: `KEY_COLOR_FORMAT = COLOR_FormatSurface`, `KEY_FRAME_RATE = 60`, `KEY_OPERATING_RATE = 60`, `KEY_PRIORITY = 0`, `KEY_LOW_LATENCY = 1` (API 30+), `KEY_LATENCY = 1`, `KEY_MAX_B_FRAMES = 0`, `KEY_I_FRAME_INTERVAL = 2`.
     - Live runtime updates via `AMediaCodec_setParameters`: `PARAMETER_KEY_VIDEO_BITRATE` (in **bps**) and `PARAMETER_KEY_REQUEST_SYNC_FRAME`.
   - **Ultra-Low-Latency Audio (`ndk_audio_pipeline.cpp`)**:
     - Internal game/media audio (`AudioPlaybackCapture`) + optional mic via **NDK `AAudio`** (`AAUDIO_PERFORMANCE_MODE_LOW_LATENCY`, `EXCLUSIVE`/MMAP where supported) → mixed in C++20 → **`libopus` (ARM64 NEON)** 48 kHz stereo @ 96–128 kbps (`<10 ms` capture latency).
   - **SoC Scheduler & Thermal Integration (`ndk_adpf_monitor.cpp`)**:
     - Uses **ADPF (`APerformanceHintManager` + `AThermalManager`)** to register the encoder + transport threads with the Linux kernel's **Energy-Aware Scheduler (EAS)** at an explicit **16.67 ms** frame deadline—holding steady 60fps on mid-tier cores without overheating big cores.
     - Reacts to `ATHERMAL_STATUS_MODERATE` by notifying `core/`'s local ABR/thermal controller before OS throttling drops FPS.
   - **Native C++20 Network & FEC (`ndk_transport.cpp`)**:
     - Uses `libdatachannel` (WebRTC ICE/DTLS/SRTP/TWCC) for 4G/5G WAN and direct Linux UDP sockets (`sendmmsg`/`recvmmsg`, `IP_TOS` DSCP EF/CS4) for LAN/USB NCM, paired with `core/fec/` **ARM64 NEON SIMD FEC**.
3. **Optional Phase 4 Upgrade — Native ARM64 Engine A+ Companion (`shell` UID)**:
   - Compiled via the same C++20 NDK toolchain and pushed alongside `scrcpy-server` (keeping `third_party/scrcpy` 100% untouched). Runs in `app_process` (`shell` UID) to pair `scrcpy`'s screen-off + Virtual Display + `REMOTE_SUBMIX` audio with native `AMediaCodec` dynamic ABR + UDP/NEON-FEC transport.

### 5.2 Android Module & Package Layout (`app/`)

```text
app/
├── build.gradle.kts                    # Gradle Kotlin + externalNativeBuild CMake (NDK 28/29)
└── src/main/
    ├── cpp/                            # C++20 Android NDK Hot Path (links ../../core/)
    │   ├── CMakeLists.txt
    │   ├── jni_bridge.cpp              # Thin lifecycle/control JNI boundary (zero frame copies)
    │   ├── ndk_video_encoder.cpp       # AMediaCodec + AHardwareBuffer zero-copy H.265/H.264 + ABR
    │   ├── gles_privacy_shader.cpp     # <0.5 ms GPU blur / banner mask / BRB renderer
    │   ├── ndk_audio_pipeline.cpp      # AAudio MMAP + AudioPlaybackCapture + libopus (NEON)
    │   ├── ndk_adpf_monitor.cpp        # APerformanceHintManager (16.67ms) + AThermalManager
    │   └── ndk_transport.cpp           # libdatachannel WebRTC + UDP sendmmsg + NEON FEC
    └── kotlin/works/dreamteam/xiascreen/
        ├── XiaScreenApp.kt
        ├── ui/                         # Material 3 Compose: dashboard, QR/mDNS pairing, settings, mini-HUD
        ├── service/                    # ScreenCaptureService (mediaProjection|microphone), quick-actions
        ├── network/                    # ConnectivityManager failover, WifiLock, USB NCM/ADB detector
        └── privacy/                    # Local-only NotificationListenerService + hard package/OTP rules
```

---

## 6. Agentic Architecture: Coding LLM + Jev (`tools/jev-advisor/`) & Optional Local QA MCP

XiaScreen keeps a **strict boundary** between **dev-time agentic autonomy** and **runtime product execution**:

### 6.1 Dev-Time Autonomous Engineering Loop: Coding LLM + Jev (`@typesafe-ai/sdk` TypeScript)

Instead of embedding Jev inside XiaScreen's streaming runtime, **Jev (`@typesafe-ai/sdk`) is used by the coding LLM as its System One decision model** via a small standalone TypeScript CLI in `tools/jev-advisor/`:

- **Why LLM + Jev Together**:
  - The **Coding LLM** (Antigravity / AI developer) handles deep reasoning, C++20/Kotlin code generation, debugging, and running builds/benchmarks.
  - Whenever an autonomous engineering session hits a branching judgment call (e.g., library/API choice, compiler/CI error triage, ABR tuning tradeoff, PR readiness gate, or Linux vs. Windows fallback strategy), the LLM formats a concise structured `state` and calls **`tools/jev-advisor/` → Jev (`TypeSafeClient`: `choice`, `score`, `noul`)** at ~70–170 ms p50 and `$0.042 / 1M input tokens ($0 output)`.
  - This allows long autonomous development runs **without interrupting the user for input**, while recording every decision transparently in commit notes or plan logs.
- **Core Dev-Time Decision Schemas in `tools/jev-advisor/`**:
  1. `decideArchitectureOption`: Picks among concrete implementation tradeoffs (e.g., dependency/API choice, protocol framing, fallback priority) against XiaScreen's invariants (`C++20`, `Linux+Windows parity`, `≥1080p60`, `$0 runtime`).
  2. `triageBuildOrTestFailure`: Classifies CMake/MSVC/GCC/NDK/Gradle/soak-test failures (`fix_code`, `adjust_platform_shim`, `rerun_flake`, `escalate_to_user`) with confidence score.
  3. `evaluateBenchmarkGate`: Scores 1080p60 soak telemetry (`p1_fps`, `p95_latency`, `cpu_pct`, `reconnect_ms`) across Linux and Windows to approve/reject a milestone gate (`pass`, `tune_abr`, `tune_pacing`, `block`).
- **Secret Hygiene**:
  - Reads `process.env.TYPESAFE_API_KEY` exclusively (locally sourced from `~/.config/opencode/typesafe.env` or untracked `.env`).
  - **Never committed, never logged, and never referenced by `core/`, `pc-bridge/`, `app/`, or `web-client/`.**

### 6.2 Optional Local-Only MCP Control Bridge for Automated Android QA (`pc-bridge/`)
- Entirely opt-in and localhost-only (`127.0.0.1` / Unix socket / Named Pipe, disabled by default).
- Allows an external coding/QA LLM (during testing or user-enabled automation) to read stream telemetry, grab a frame snapshot, and issue `scrcpy` `ControlMessage` inputs (`tap`, `swipe`, `launch_app`, `set_display_power`) over USB/LAN.
- Protected by deterministic local allow/deny rules in `core/` (blocks settings/banking/uninstall actions by default) plus a **single-click Hardware Kill-Switch** on PC and Android notification.

---

## 7. Affordability & Cost Breakdown (True $0.00/Month Runtime)

| Component | Solution Chosen | Runtime Monthly Cost | Notes |
| --- | --- | --- | --- |
| **Core, PC Bridge, Android App, Web Client** | C++20 + Kotlin + `third_party/scrcpy` (Apache-2.0) + `libdatachannel` + `Asio` + `libopus` | **$0.00** | 100% open source, zero runtime cloud APIs |
| **USB & Local Wi-Fi Transport** | Direct ADB Reverse / Inbox USB NCM / LAN UDP+FEC / Local WebRTC | **$0.00** | Works completely offline / air-gapped |
| **4G/5G NAT Traversal (P2P ~80–85%)** | Cloudflare STUN (`stun.cloudflare.com`) + minimal signaling (Cloudflare Worker free tier / Tailscale) | **$0.00** | Unlimited free STUN; tiny SDP/ICE JSON only |
| **4G/5G Symmetric CGNAT TURN Relay** | **Cloudflare Realtime TURN Free Tier** | **$0.00** up to **1 TB/mo** ($0.05/GB after) | 1 TB ≈ **~222 hours/mo** of 10 Mbps HEVC 1080p60 relayed video |
| **Dev-Time LLM + Jev Autonomy (`tools/jev-advisor/`)** | `@typesafe-ai/sdk` ($0.042 / 1M input tokens, $0 output) | **~$0.00–$0.05/mo (dev only)** | Zero runtime cost for XiaScreen users |
| **Total Runtime Cost** | **Linux / Windows / Android User** | **$0.00 / month** | Zero subscriptions, zero AI runtime dependency |

---

## 8. Target Repository Architecture

```text
XiaScreen/
├── AGENTS.md                         # Repo rules, C++20/Kotlin/TS conventions, dev-time LLM+Jev rules
├── CMakeLists.txt                    # Top-level C++20 build (core + pc-bridge + tests)
├── CMakePresets.json                 # Standardized linux-debug (ASan/UBSan), linux-release, windows-release
├── .gitignore                        # Secret/build/CMake/Gradle/artifact exclusions
├── .gitmodules                       # Submodule: third_party/scrcpy (v5.1, READ-ONLY)
├── docs/
│   └── plans/
│       ├── initial.prompt.txt        # Verbatim initial prompt + follow-up & 2026-12-20 revision directives
│       └── initial.plan.md           # This comprehensive architecture & implementation plan
├── third_party/
│   └── scrcpy/                       # Git submodule: genymobile/scrcpy v5.1 (DO NOT EDIT)
├── core/                             # Pure OS-agnostic C++20 library (Linux + Windows + Android NDK)
│   ├── CMakeLists.txt
│   ├── include/xiascreen/
│   │   ├── protocol/                 # scrcpy v5.1 12-byte demuxer + 23 ControlMessage encoders
│   │   ├── buffer/                   # Lock-free SPSC/MPSC ring buffers (zero per-frame alloc)
│   │   ├── fec/                      # SIMD Reed-Solomon / XOR FEC (AVX2, SSE4.2, ARM64 NEON, scalar)
│   │   ├── pacing/                   # Jitter buffer, PTS frame pacer, IDR recovery state machine
│   │   ├── abr/                      # Deterministic 1080p60-preserving ABR, thermal & failover engine
│   │   └── privacy/                  # Deterministic <1 ms package blocklist & OTP redaction rules
│   ├── src/
│   └── tests/                        # GoogleTest/Catch2 unit, fuzz, FEC, & chaos tests
├── pc-bridge/                        # Cross-OS C++20 PC Daemon (Linux + Windows first-class parity)
│   ├── CMakeLists.txt
│   ├── src/
│   │   ├── main.cpp                  # CLI + --doctor (Linux udev/VA-API & Windows timer/GPU/USB checks)
│   │   ├── net/                      # Standalone Asio (epoll/IOCP): ADB mux, WS server, libdatachannel
│   │   ├── obs/                      # obs-websocket v5 client + scene/privacy automation
│   │   ├── watchdog/                 # 250 ms heartbeat, <500 ms USB reconnect, Wi-Fi/5G failover
│   │   ├── decode/                   # 100 ms GPU HW probe + optional FFmpeg HW decode pipeline
│   │   └── platform/
│   │       ├── linux/                # timerfd, rtkit, PipeWire sink (libpipewire-0.3), VA-API/NVDEC, optional libusb
│   │       └── windows/              # HiRes WaitableTimer, MMCSS, D3D11VA (LUID-matched), Spout2/DXGI recovery
│   └── tests/                        # Cross-OS socket, reconnect, and timing tests
├── app/                              # Android App: Kotlin Compose UI + C++20 NDK Hot Path
│   ├── build.gradle.kts
│   └── src/main/{kotlin,cpp,res}/
├── web-client/                       # Zero-install Browser & OBS Browser Source receiver
│   ├── package.json                  # TypeScript + WebCodecs + WebRTC + WebGL2/Canvas (/obs clean mode)
│   └── src/
├── tools/
│   └── jev-advisor/                  # DEV-TIME ONLY TypeScript CLI (@typesafe-ai/sdk) for coding LLM
│       ├── package.json
│       └── src/
├── .github/workflows/                # CI Matrix: ubuntu-latest (ASan/UBSan/TSan) + windows-latest (MSVC) + Android
└── scripts/                          # scrcpy builder, Linux udev/doctor helper, 1080p60 soak/netem benchmarks
```

---

## 9. Phased Implementation Roadmap & Milestones

> **Execution Gate**: No implementation code will be written until this revised plan (`docs/plans/initial.plan.md`) is reviewed and approved.

### Phase 1: MVP `v0.1` — Plug-and-Play 1080p60 USB (+ 1-Click LAN) PC Listener
*(Matches the exact Scope Boundary and 7 Pass/Fail Exit Criteria defined in **Section 1.1**.)*
- **Deliverables**:
  - Top-level `CMakeLists.txt` + `CMakePresets.json` (`linux-debug` with ASan/UBSan, `linux-release`, `windows-release`) + dual-OS GitHub Actions CI (`ubuntu-latest` + `windows-latest`).
  - `core/` C++20 library: zero-copy `scrcpy v5.1` 12-byte demuxer, `ControlMessage` encoder, lock-free SPSC ring buffer, reconnect watchdog state machine, and GoogleTest unit suite.
  - `pc-bridge/` (`xiascreen`) C++20 MVP (standalone `Asio` on `epoll`/`IOCP` + Linux `timerfd` / Windows `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`): **Always-Listen** USB hot-plug (`adb track-devices`), automatic `scrcpy-server v5.1` 1080p60 + Opus launch, 1-click USB→5 GHz Wi-Fi Wireless ADB transition, 250 ms reconnect watchdog, `--doctor` OS health check, and zero-transcode local HTTP/WebSocket server (`http://127.0.0.1:8765` + permanent `/obs` endpoint).
  - `web-client/` MVP (compiled and embedded directly into the `xiascreen` binary): WebCodecs (`VideoDecoder` + `AudioDecoder` + Web Audio) Canvas/WebGL2 renderer with 100 ms HW H.265/H.264 probe, always-alive `/obs` clean mode, FPS/latency/bitrate HUD, and basic click/touch control.
  - `tools/jev-advisor/` (dev-only TypeScript CLI using `@typesafe-ai/sdk` + local `TYPESAFE_API_KEY` env loader) so the coding LLM can invoke Jev cleanly in Phases 2–5.
- **Exit Gate**: All **7 Hard Pass/Fail MVP Exit Criteria in Section 1.1(C)** pass on Linux and Windows CI/host verification.

### Phase 2: Android App (`app/`) — Kotlin Compose UI + C++20 NDK Scaffold + Wi-Fi 1080p60
- **Deliverables**:
  - Gradle Kotlin + Jetpack Compose project (`compileSdk = 36/37`, `minSdk = 29`) with `externalNativeBuild` CMake linking `core/` via NDK 28/29.
  - Companion Mode: **Zero-IP mDNS (`_xiascreen._tcp.local.`) PC auto-discovery** + 1-time QR trust pairing (Ed25519 device key) + Android 11+ Wireless ADB assistant, USB data/speed & Wi-Fi 5/6 GHz readiness checks, `WifiLock(WIFI_MODE_FULL_LOW_LATENCY)`.
  - Local telemetry publisher (ADPF `AThermalManager`, battery temp, Wi-Fi band/RSSI/link speed, cellular RSRP/SINR) feeding `pc-bridge`'s deterministic C++20 ABR + `obs-websocket` v5 scene automation.
  - Local-only `NotificationListenerService` + hard package/OTP privacy blocklist (zero cloud calls).
- **Exit Gate**: `./gradlew :app:assembleDebug :app:lintDebug :app:testDebugUnitTest` pass cleanly (including C++20 NDK ARM64 build); sustained **1080p @ 60fps** over 5 GHz Wi-Fi (PC wired) for 30 minutes with `<55 ms` latency and zero thermal crashes.

### Phase 3: Standalone Android C++20 NDK Engine B (`AMediaCodec` + `libdatachannel` WebRTC + SIMD FEC) for 4G/5G & Zero-ADB
- **Deliverables**:
  - `ScreenCaptureService` (`foregroundServiceType="mediaProjection|microphone"`).
  - C++20 NDK `ndk_video_encoder.cpp` (`AMediaCodec` + `AHardwareBuffer` zero-copy H.265/H.264, `KEY_LOW_LATENCY=1`, `KEY_MAX_B_FRAMES=0`, live `PARAMETER_KEY_VIDEO_BITRATE` in bps + PLI sync-frame trigger) + `gles_privacy_shader.cpp` (<0.5 ms GPU blur/mask/BRB).
  - `ndk_audio_pipeline.cpp` (`AAudio` MMAP + `AudioPlaybackCapture` + `libopus` NEON) and `ndk_adpf_monitor.cpp` (`APerformanceHintManager` 16.67 ms deadline).
  - `core/fec/` SIMD Reed-Solomon/XOR FEC (**ARM64 NEON** on Android ↔ **AVX2/SSE4.2** on PC) + `libdatachannel` WebRTC (Cloudflare STUN + Cloudflare Realtime TURN fallback + minimal signaling worker) + **inbox USB NCM** zero-ADB direct mode + seamless USB NCM ↔ Wi-Fi ↔ 5G/4G failover.
- **Exit Gate**: Sustained **1080p @ 60fps** over real 4G/5G cellular (and `tc netem` 8 Mbps / 1.5% loss / 45 ms RTT profile) into Linux & Windows `pc-bridge` and OBS Browser Source with dynamic ABR + 0-RTT FEC keeping FPS ≥ 58–60.

### Phase 4: Native Zero-Copy GPU Decode → OBS Sinks (Linux PipeWire + Windows D3D11VA/Spout2) & Optional Engine A+
- **Deliverables**:
  - `pc-bridge/src/decode/`: 100 ms GPU HW capability self-test probe (HEVC/H.264/AV1).
  - `platform/linux/`: FFmpeg `VA-API` / `NVDEC` / `Vulkan Video` zero-copy decode → **PipeWire** (`libpipewire-0.3`) direct OBS source + `timerfd`/`rtkit` pacing + optional `--usb-raw` `libusb-1.0` transport.
  - `platform/windows/`: `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` + **MMCSS** pacing + **D3D11VA** (matched to OBS GPU adapter LUID) → **Spout2 / DXGI Shared Texture** with automatic `DXGI_ERROR_DEVICE_REMOVED` recovery and automatic fallback to WebCodecs Mode 2.
  - Optional sibling native ARM64 Engine A+ companion `.so` (keeping `third_party/scrcpy` read-only) adding live `AMediaCodec` ABR + UDP/FEC to `scrcpy` Virtual Display + screen-off capture.
- **Exit Gate**: Verified **<1.5% PC CPU** and **≤24 ms USB glass-to-glass latency** into native OBS on both Linux (PipeWire) and Windows (Spout2/DXGI) with verified graceful fallback on driver/GPU reset.

### Phase 5: Dual-OS Chaos/Soak Hardening, Optional Local QA MCP & Release Packaging
- **Deliverables**:
  - Automated **Linux + Windows 60-minute 1080p60 soak & chaos benchmark suite** (`scripts/bench/`): synthetic 60 Hz phone timestamp overlay, PC frame-interval/PTS percentile logger (`p50`/`p95`/`p99`/`1% low FPS`), USB cable-drop recovery test, GPU-reset fallback test, and `tc netem` / Windows Clumsy cellular emulation.
  - Opt-in localhost-only QA MCP control bridge in `pc-bridge` with deterministic local allowlist and single-click Hardware Kill-Switch.
  - **Plug-and-Play Packaging**: Single self-contained portable Linux binary / AppImage (+ optional `systemd --user` service & 1-command `udev` setup) and portable Windows `xiascreen.exe` (system tray always-listen mode, embedded `web-client`, zero custom USB drivers, zero runtime dependencies) + signed Android APK guide + OBS 1-minute setup guide.
- **Exit Gate**: Full regression + 60-minute soak suite green on **both Linux and Windows** meeting every SLA target in Section 10.

---

## 10. Verification & Dual-OS (Linux + Windows) 1080p60 SLA Acceptance Matrix

Every streaming phase must pass measurable telemetry targets on **both Linux and Windows**:

| Metric | USB Cable (Engine A / NCM) | 5 GHz Wi-Fi LAN (PC Wired) | 5G Cellular (Engine B WebRTC+FEC) | 4G LTE (Good Signal, Engine B) |
| --- | --- | --- | --- | --- |
| **Resolution** | ≥ 1920×1080 | ≥ 1920×1080 | ≥ 1920×1080 | ≥ 1920×1080 |
| **Sustained FPS (p50 / 1% low)** | 60.0 / ≥ 59.5 | 60.0 / ≥ 58.5 | 60.0 / ≥ 58.0 | ≥ 59.0 / ≥ 56.0 |
| **Glass-to-Glass Latency (p95, Native / Browser)** | ≤ 26 ms / ≤ 40 ms | ≤ 45 ms / ≤ 60 ms | ≤ 95 ms / ≤ 110 ms | ≤ 135 ms / ≤ 150 ms |
| **Frame Drops (60-min soak, Linux & Windows)** | < 0.05% | < 0.3% | < 0.8% | < 1.5% |
| **USB Unplug/Replug Auto-Recovery** | ≤ 500 ms (OBS source stays alive) | N/A | N/A | N/A |
| **Audio/Video Drift** | ≤ 15 ms | ≤ 25 ms | ≤ 35 ms | ≤ 45 ms |
| **PC CPU Usage (`pc-bridge` + HW Decode)** | ≤ 2% (Native) / ≤ 5% (Web) | ≤ 3% / ≤ 6% | ≤ 4% / ≤ 8% | ≤ 4% / ≤ 8% |
| **Memory Growth (60-min soak, ASan/RSS check)** | 0 B/min leak (flat RSS) | Flat RSS | Flat RSS | Flat RSS |
| **Phone Thermal (60-min soak)** | ≤ `LIGHT` (screen off) | ≤ `MODERATE` | ≤ `MODERATE` | ≤ `MODERATE` |

---

## 11. Key Technical Risks & Mitigations

| Risk | Impact | Concrete Mitigation |
| --- | --- | --- |
| **Windows USB driver conflicts & Selective Suspend** | Drops USB stream or breaks ADB/MTP | Default to standard WHQL ADB + inbox `usbncm.sys` (raw WinUSB strictly opt-in); 250 ms heartbeat watchdog auto-rebinds USB in `<500 ms` or fails over to Wi-Fi; `--doctor` detects USB Selective Suspend. |
| **Windows 15.6 ms timer judder & Firewall blocks** | 45–55fps stutter or silent UDP blackhole | `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` + MMCSS thread class on Windows; outbound/reverse sockets + `127.0.0.1` OBS bind bypass inbound Firewall friction. |
| **Linux GPU/OBS fragmentation (`v4l2loopback`, Wayland, NVIDIA)** | Kernel-update breakage or black screen | Use **PipeWire (`libpipewire-0.3`)** instead of `v4l2loopback`; run 100 ms HW decode probe across VA-API/NVDEC/Vulkan with instant fallback to H.264 HW or universal WebCodecs OBS Browser Source. |
| **Windows Optimus dual-GPU & TDR (`DXGI_ERROR_DEVICE_REMOVED`)** | Black texture in OBS or crash on game alt-tab | Match D3D11 decode device to OBS's GPU adapter LUID; catch `DXGI_ERROR_DEVICE_REMOVED` to cleanly recreate device/swapchain or fail over to WebCodecs without crashing `pc-bridge`. |
| **C++20 memory/concurrency bugs across Linux & Windows** | Crashes or leaks during long streams | Strict C++20 RAII (`std::unique_ptr` deleters, `ComPtr`, `std::span`, `std::jthread`), `-Werror`/`/WX`, lock-free bounded ring buffers, and mandatory **ASan + UBSan + TSan** in CI + 60-minute flat-RSS soak tests. |
| **Android OEM encoder quirks (Xiaomi/HyperOS, Samsung, MediaTek)** | Stutter, ignored `KEY_LOW_LATENCY`, or background kill | Mod-16 safe 1920×1080 alignment; automatic HW codec fallback (`c2.qti`/`c2.mtk`/`c2.exynos` → default); HyperOS "USB Debugging (Security Settings)" + battery optimization onboarding check; `BITRATE_MODE_CBR` guardrail for Android 12+ VBR quality floor on 4G/5G. |
| **Android 15+ halts `MediaProjection` on screen lock** | Sudden black stream in Engine B | Catch `MediaProjection.Callback.onStop()`, render clean GLES BRB frame + trigger local `obs-websocket` BRB scene immediately; recommend Engine A (`scrcpy` Virtual Display + screen-off) whenever USB/LAN ADB is available. |
| **Accidental secret commit (`TYPESAFE_API_KEY`)** | Credential leak | `.gitignore` blocks all `.env`/`*.env`/key files; `tools/jev-advisor/` reads `process.env.TYPESAFE_API_KEY` only (dev-time only; never compiled into XiaScreen binaries). |

---

## 12. Summary of Recommended Defaults (Ready for Review)

Unless adjusted during your review, implementation will proceed with these defaults:
1. **Unified Package / App ID**: **`works.dreamteam.xiascreen`** identically across **Windows** (MSIX/AUMID), **Linux** (FreeDesktop/AppStream/D-Bus/systemd), **Android** (`applicationId`/`namespace`/Kotlin package), and C++20 (`works::dreamteam::xiascreen`).
2. **Default Streaming SLA**: `1920×1080 @ 60fps` minimum (`Opus 128 kbps` stereo audio), equal stability on **Linux and Windows**.
3. **Core Systems Language**: **Modern C++20** (`core/`, `pc-bridge/`, `app/src/main/cpp/` via CMake — **no Rust**), paired with **Kotlin + Jetpack Compose** (`app/` UI) and minimal **TypeScript WebCodecs** (`web-client/`).
4. **Cross-OS PC Architecture**: Single C++20 standalone `Asio` (`epoll`/`IOCP`) core + thin Linux (`timerfd`/`rtkit`/PipeWire/VA-API) and Windows (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`/MMCSS/D3D11VA/Spout2) shims, always backed by universal WebCodecs OBS Browser Source + native `scrcpy` fallback.
5. **Capture & Transport Strategy**: **Engine A (`third_party/scrcpy` v5.1)** over standard ADB Reverse / clean 5 GHz Wi-Fi (screen-off + 1080p Virtual Display); **Engine B (Kotlin + C++20 NDK `AMediaCodec`/`AHardwareBuffer`/`AAudio`/`ADPF` + `libdatachannel` WebRTC + NEON/AVX2 SIMD FEC)** over inbox USB NCM, noisy Wi-Fi, and 4G/5G WAN.
6. **LLM + Jev Autonomy Split**: **Jev (`@typesafe-ai/sdk` TypeScript)** lives strictly in `tools/jev-advisor/` as the **coding LLM's dev-time System One decision model**; XiaScreen runtime is **100% local, offline-capable, and $0.00/month**.
7. **Next Step Upon Approval**: Begin **Phase 1 (MVP `v0.1`)** on `feat/initialize` (or a new `feat/phase1-cpp-core` branch) to build `core/` + `pc-bridge/` (C++20 Linux/Windows CMake) + `scrcpy` USB 1080p60 + `web-client/` WebCodecs MVP + `tools/jev-advisor/`, and benchmark against Section 1.1(C) and Section 10.
