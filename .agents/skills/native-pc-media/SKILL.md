---
name: native-pc-media
description: >-
  Guides engineering, debugging, and verification of XiaScreen's native C++20 PC
  media viewer (FFmpeg hardware/software decoding, SDL3 YUV/NV12 GPU rendering,
  low-latency Opus/SDL3 audio, touch/key input, and gaming FPS tuning) alongside
  the cross-OS pc-bridge. Use when working on native PC playback, gaming FPS
  drops, hardware decoding (VA-API/D3D11VA), SDL3 rendering, or scrcpy stream
  tuning.
---

# XiaScreen Native PC Media Engineering

Procedural playbook for building, debugging, and verifying XiaScreen's native
C++20 PC playback pipeline with first-class Linux and Windows parity.

Read [references/native-media-architecture.md](./references/native-media-architecture.md)
for full API contracts, interop details, and codec tuning parameters.

## Core Principles

1. **Zero-browser hot path for PC gaming**: Route demuxed `scrcpy v5.1` video
   and audio packets directly from `ScrcpySession` into the native C++20 decode
   and render pipeline (no WebSocket framing, loopback TCP hop, or JS main
   thread).
2. **Never break the H.264/H.265 GOP chain**: Never silently drop a single
   delta (P) frame and keep decoding subsequent P-frames. Either decode every
   packet in order and drop only *decoded* frames at the presentation slot
   ("latest-frame mailbox"), or enter an explicit `awaiting_keyframe` state and
   coalesce a single `ResetVideo` request.
3. **Graceful HW-to-SW decode fallback**: Always probe platform hardware decode
   first (`VA-API` on Linux, `D3D11VA` on Windows, `VideoToolbox` on macOS),
   handle `AV_HWACCEL_FLAG_ALLOW_PROFILE_MISMATCH` for H.264, and fall back
   cleanly to multi-threaded slice/low-latency software decode when GPU drivers
   (such as `intel-media-driver` on Linux) are absent.
4. **Always-optional CMake integration**: Native viewer dependencies (`SDL3`,
   `libavcodec`, `libavutil`, `libswresample`) must auto-detect cleanly so
   headless/minimal CI builds (`linux-debug`, `linux-release`, `windows-release`)
   still build and pass 100% of core and bridge tests when native media deps are
   absent (`-DXIASCREEN_ENABLE_NATIVE_VIEWER=AUTO|ON|OFF`).
5. **RAII & Thread Ownership**:
   - Wrap every FFmpeg/SDL handle (`AVCodecContext`, `AVFrame`, `AVPacket`,
     `AVBufferRef`, `SwrContext`, `SDL_Window`, `SDL_Renderer`, `SDL_Texture`,
     `SDL_AudioStream`) in `std::unique_ptr` with custom deleters.
   - Keep `SDL_Window` / `SDL_Renderer` / `SDL_PollEvent` strictly on the main
     thread (required by Wayland, Win32, and Cocoa).
   - Run `asio::io_context` on a background `std::jthread`, video decoding on a
     dedicated decode `std::jthread`, and audio decoding on a dedicated audio
     thread or SDL audio stream feeder.
   - Pass decoded video frames through a single-slot **latest-frame mailbox**
     (`std::mutex` + `AVFrame` swap) so rendering always displays the freshest
     frame with zero queue accumulation.

## Diagnosis Workflow (Gaming FPS Drops)

1. **Check host GPU acceleration**:
   - Linux: run `vainfo --display drm --device /dev/dri/renderD128` and
     `xiascreen --doctor`. Missing `intel-media-driver` (Intel) or Mesa VA-API
     causes software fallback in both native and browser viewers.
   - Windows: verify D3D11VA support via `xiascreen --doctor` and Direct3D 11
     renderer selection.
2. **Isolate phone encoder vs PC decoder**:
   - Compare `http://127.0.0.1:8765/health` `videoFrames`/sec (bridge ingress
     rate) against rendered FPS in the native HUD (`F3`) or browser monitor.
   - If bridge ingress drops during gaming, inspect phone resolution (`wm size`),
     encoder load, and thermal throttling; test `--max-size 1920` (or `1280`),
     `--bitrate 8000000`, and `--codec-options` (`max-bframes=0`,
     `i-frame-interval=2`).
   - If bridge ingress stays near 60 fps while displayed FPS drops, inspect
     decoder throughput, hardware accel status, and frame mailbox skips.
3. **Verify zero-regression builds**:
   - Build and run `ctest --preset linux-debug --output-on-failure` (ASan + UBSan)
     and `ctest --preset linux-release --output-on-failure`.
   - Run `(cd web-client && npm run typecheck && npm test && npm run build)` if
     browser files changed.
   - Exercise a real USB device or deterministic synthetic H.264 + Opus stream
     with `--viewer native` (and verify `--viewer browser` / `/obs` stay intact).
