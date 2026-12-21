# Native C++20 PC Viewer & Gaming FPS Optimization Plan

- **Plan ID / Prefix**: `native-pc-viewer`
- **Verbatim Prompt**: [native-pc-viewer.prompt.txt](native-pc-viewer.prompt.txt)
- **Related Plans**: [initial.plan.md](initial.plan.md) · [validation-android.plan.md](validation-android.plan.md) · [pc-audio-stats.plan.md](pc-audio-stats.plan.md)
- **Installed Skills & Reference Knowledge**:
  - Workspace skill (tracked): [`.agents/skills/native-pc-media/SKILL.md`](../../.agents/skills/native-pc-media/SKILL.md) + [architecture reference](../../.agents/skills/native-pc-media/references/native-media-architecture.md)
  - Installed upstream skills (via `npx skills`, tracked in [`skills-lock.json`](../../skills-lock.json)): `modern-cpp` (Trail of Bits), `cpp-coding-standards` & `cpp-testing` (ECC), `cpp` (Mindrally), `cmake` (low-level-dev-skills), `ffmpeg` (agent-video-toolkit)

---

## 1. Root-Cause Research Summary (Why Gaming FPS Drops)

Inspection of the current pipeline (`ScrcpySession` → `HttpWsServer` → `web-client`), `third_party/scrcpy` v5.1, and the host/device environment identified five concrete bottlenecks during 3D Android gaming:

1. **Browser-based decode + Canvas 2D overhead**:
   - The current PC pipeline frames every video/audio packet twice (20-byte XiaScreen envelope + RFC 6455 WebSocket frame), pushes it over loopback TCP to Chrome, copies into JS `ArrayBuffer`s, decodes video + Opus audio on the JS main thread, and blits frames through Canvas 2D (`ctx2d.drawImage`) and the browser compositor.
   - On Linux hosts without Chrome VA-API acceleration enabled (or without `intel-media-driver` installed for Intel iGPUs), WebCodecs silently falls back to CPU software decode inside Chrome, causing severe frame drops when full-screen 60 fps gaming motion saturates the stream.
2. **Broken H.264/H.265 delta-frame dropping in `web-client/src/video.ts` and `http_ws_server.cpp`**:
   - `web-client/src/video.ts` silently drops non-keyframe packets whenever `decoder.decodeQueueSize > 2` without entering `awaitingKey` mode. Dropping a single H.264 P-frame breaks reference pictures for the rest of the GOP (up to 2 s), triggering decode errors, decoder teardown, forced `automaticOnly` fallback, and `request_reset_video` encoder resets on the phone.
   - `WsClientSession::enqueue_frame` could also evict `write_queue_.front()` while an `async_write` is in flight when saturated, corrupting the WebSocket framing stream.
3. **Unnecessary WebSocket framing overhead when zero browser clients are connected**:
   - `ScrcpySession` previously framed and broadcast every video/audio packet even when no WebSocket client was connected.
4. **Full native phone panel resolution + missing `max-bframes=0` during gaming**:
   - Default `max_size = 0` streams the phone's full panel (e.g. `1080×2436` = 2.63M pixels, 27% above 1080p) at `16 Mbps` while the phone's GPU/SoC (e.g. MediaTek / Snapdragon) is already thermally constrained by the game.
   - Explicitly passing `max-bframes=0` alongside `i-frame-interval=2` guarantees zero B-frame reordering delay across Android SoCs, and offering a `--preset gaming` profile (`--max-size 1920 --bitrate 12000000 --max-fps 60`) reduces encoder/decoder pressure while keeping crisp 1080p60.
5. **Host VA-API driver visibility**:
   - `xiascreen --doctor` did not previously verify Linux VA-API / hardware video decode readiness (e.g., detecting missing `intel-media-driver` on Intel UHD Graphics 620 where `vainfo` fails and forcing CPU fallback).

---

## 2. Target Architecture: Native C++20 PC Viewer (Primary) + Optional Browser/OBS

```text
Android Phone (scrcpy-server v5.1 via ADB reverse TCP)
   │  video / audio / control sockets
   ▼
pc-bridge (AlwaysListenDaemon, Asio io_context on std::jthread)
   ├── ScrcpyStreamDemuxer (zero-copy core/)
   │     ├──► NativeMediaSink (direct in-process handoff, zero WS/TCP overhead)
   │     │      ├── VideoDecodeThread (std::jthread)
   │     │      │     ├── VideoConfigMerger (SPS/PPS/VPS prepend + GOP-safe keyframe gate)
   │     │      │     ├── FFmpeg AVCodecContext (AV_CODEC_FLAG_LOW_DELAY,
   │     │      │     │     HW VA-API / D3D11VA auto-probe + slice-threaded SW fallback)
   │     │      │     └── LatestFrameMailbox (single-slot overwrite, never breaks GOP)
   │     │      │           │ (SDL user wake-up event)
   │     │      │           ▼
   │     │      │     Main Thread: SdlNativeViewer (SDL3 GPU Renderer)
   │     │      │       • NV12 / IYUV GPU texture shaders + BT.709/BT.601 colorspace
   │     │      │       • Aspect-correct letterboxing & rotation resize
   │     │      │       • Lightweight toggleable HUD (SDL_RenderDebugText, F3)
   │     │      │       • Direct mouse/touch/wheel/hotkey → ScrcpySession control
   │     │      └── AudioDecodeThread (std::jthread)
   │     │            └── FFmpeg Opus + libswresample → SDL_AudioStream (48kHz F32,
   │     │                  automatic low-latency drift clamp, instant playback)
   │     └──► HttpWsServer (skipped when 0 WS clients; caches headers for late-joining /obs)
   └── StatusHttpServer (read-only companion /status unchanged)
```

---

## 3. Implementation Plan

### Phase A: Fix Bridge & Browser Gaming Bottlenecks
1. **Zero-copy bypass when no browser clients are connected** (`pc-bridge/src/net/http_ws_server.*`, `pc-bridge/src/session/scrcpy_session.*`):
   - Add fast `has_clients()` check on `HttpWsServer` and skip `build_media_envelope` + `broadcast_binary_envelope` for uncached media packets when 0 WS clients are attached.
   - Fix `WsClientSession::enqueue_frame` so an active in-flight write at `write_queue_.front()` is never evicted (`write_queue_.size() > 1` check when trimming queued backlog).
   - Add direct `NativeMediaSink` callback hooks on `ScrcpySession` (`on_video_packet`, `on_audio_packet`, `on_video_format`, `on_audio_codec`, `on_session_reset`) so native decoding receives raw demuxed payloads directly in-process.
   - Update `scrcpy-server` launch options to include `max-bframes=0` alongside `i-frame-interval=2` and support `--preset gaming`.
2. **Fix GOP-breaking P-frame drop in `web-client/src/video.ts`**:
   - Raise queue threshold from `2` to `8` so normal 60 fps gaming bursts do not drop packets.
   - If severe browser backlog forces skipping a delta packet, immediately set `this.awaitingKey = true` and coalesce a single `requestKeyframe()` rather than feeding corrupt subsequent P-frames into `VideoDecoder`.
   - Add regression tests in `web-client/tests/video.test.ts` and rebuild `pc-bridge/generated/embedded_web_client.hpp`.

### Phase B: Portable Pure-C++20 Native Media Building Blocks (Always Compiled & Unit Tested)
Create cleanly separated, header-only / pure C++20 components under `pc-bridge/src/native/`:
1. `native_media_sink.hpp`: Pure interface for receiving demuxed video/audio/status events from `AlwaysListenDaemon` / `ScrcpySession` without coupling `ScrcpySession` to FFmpeg or SDL3.
2. `video_config_merger.hpp`: Caches SPS/PPS/VPS config packets, prepends config bytes to IDR keyframes, and enforces GOP-safe keyframe gating (`awaiting_keyframe`).
3. `latest_frame_mailbox.hpp`: Single-slot thread-safe latest-frame mailbox (counts overwritten/skipped display frames without ever dropping pre-decode reference frames).
4. `native_stats.hpp`: Thread-safe monotonic real-time metrics engine measuring ingress FPS, decoded FPS, displayed FPS, skipped frames, incoming Mbps, average decode time (ms), resolution, codec, decoder backend (`VA-API`/`D3D11VA`/`Software`), and audio state.
5. `viewport_math.hpp`: Aspect-preserving letterbox destination rectangle calculation and pointer-to-Android-coordinate mapping across portrait/landscape rotations.

### Phase C: Native FFmpeg + SDL3 PC Viewer (`XIASCREEN_NATIVE_VIEWER=AUTO|ON|OFF`)
1. **CMake auto-detection** (`CMakeLists.txt`, `pc-bridge/CMakeLists.txt`):
   - Add `XIASCREEN_NATIVE_VIEWER` cache option (`AUTO`, `ON`, `OFF`; default `AUTO`).
   - Probe `SDL3` + FFmpeg (`libavcodec`, `libavutil`, `libswresample`) cleanly via `find_package` / `PkgConfig`.
   - Define `XIASCREEN_HAS_NATIVE_VIEWER=1` when available; keep minimal CI runners (without SDL3/FFmpeg) building and passing 100% of core/bridge/native-logic tests cleanly.
2. **FFmpeg decoders** (`pc-bridge/src/native/ffmpeg_decoders.hpp/.cpp`):
   - RAII smart-pointer wrappers (`AvCodecContextPtr`, `AvFramePtr`, `AvPacketPtr`, `AvBufferRefPtr`, `SwrContextPtr`).
   - `NativeVideoDecoder`: `AV_CODEC_FLAG_LOW_DELAY`, automatic HW decode (`VA-API` on Linux, `D3D11VA` on Windows) with H.264 `AV_HWACCEL_FLAG_ALLOW_PROFILE_MISMATCH`, clean fallback to slice-threaded software decode (`FF_THREAD_SLICE`, zero frame-threading lag), and `av_hwframe_transfer_data` to `NV12` staging frame when hardware surfaces are decoded.
   - `NativeAudioDecoder`: Opus decoding via `libavcodec` + `OpusHead` extradata + `libswresample` → 48 kHz stereo `F32` PCM with RMS signal detection (`Playing` vs `Quiet`).
3. **SDL3 native window, audio & input** (`pc-bridge/src/native/sdl_native_viewer.hpp/.cpp`):
   - Runs SDL3 event/render loop on the main thread while `AlwaysListenDaemon` runs `asio::io_context` on a `std::jthread`.
   - GPU-accelerated `SDL_Renderer`, `SDL_PIXELFORMAT_NV12` / `SDL_PIXELFORMAT_IYUV` textures with proper `SDL_Colorspace`, event-driven rendering (`SDL_WaitEventTimeout` + custom wake-up event), configurable VSync (`--vsync 0|1|adaptive`, default `0` for minimum gaming latency).
   - Native low-latency audio output via `SDL_OpenAudioDeviceStream` with automatic drift clamp (`> 90 ms` trim) — zero browser autoplay friction.
   - Full mouse touch/drag, wheel scroll, right-click Back, middle-click Home, and hotkeys (`F3` stats HUD, `F11` fullscreen, `M` mute, `Alt+O` screen off, `Alt+R` rotate, `Alt+W` Wi-Fi switch).
4. **CLI & Doctor Diagnostics** (`pc-bridge/src/main.cpp`, `pc-bridge/src/platform/platform_linux.cpp`, `platform_windows.cpp`):
   - Add `--viewer <auto|native|browser|both>`, `--hwdec <auto|vaapi|d3d11va|software>`, `--vsync <0|1|adaptive>`, `--preset <default|gaming>`, `--no-hud`.
   - Default to native viewer when compiled in and a desktop display is available (`--viewer auto`); keep HTTP/WS `/obs` and `/health` alive simultaneously.
   - Enhance `--doctor` to report native viewer availability and Linux VA-API hardware decode readiness (with actionable driver hint if missing).

### Phase D: Verification & Real-Device Testing
1. **Unit & Sanitizer Tests**:
   - Add `pc-bridge/tests/native_pipeline_test.cpp` covering `VideoConfigMerger`, `LatestFrameMailbox`, `NativeStatsTracker`, `ViewportMath`, and (when FFmpeg is available) live synthetic H.264 + Opus packet decode verification (`NativeDecoderTest`).
   - Run `cmake --preset linux-debug` + `ctest --preset linux-debug --output-on-failure` (ASan + UBSan) and `linux-release`.
   - Run `web-client` `npm run typecheck && npm test && npm run build`.
2. **Real Hardware Verification**:
   - Run `xiascreen --doctor` and inspect native viewer + VA-API diagnostic output.
   - Launch `xiascreen --viewer native` against the connected physical Android phone over USB and verify live video decode, audio decode, real-time FPS/decode-time stats, and `/health` counters.
   - Update `README.md` with native viewer usage, hotkeys, and gaming recommendations.
