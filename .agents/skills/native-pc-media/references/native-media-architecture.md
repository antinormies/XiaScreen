# XiaScreen Native PC Media Reference Architecture

This reference distills verified patterns from `third_party/scrcpy` v5.1,
FFmpeg 61–63 (`libavcodec` / `libavutil` / `libswresample`), SDL3 (`3.x`), and
real-world Android gaming capture diagnostics.

## 1. End-to-End Thread & Ownership Model

```text
[Phone scrcpy-server v5.1]
   │  ADB reverse TCP (video, audio, control)
   ▼
[Asio I/O Thread (std::jthread)]
   ├── ScrcpyStreamDemuxer (Video) ──► NativeVideoSink (bounded packet queue)
   │                               └── HttpWsServer (optional browser/OBS fan-out, skipped if 0 WS clients)
   ├── ScrcpyStreamDemuxer (Audio) ──► NativeAudioSink (bounded packet queue)
   │                               └── HttpWsServer (optional)
   └── Control Socket ◄─────────────── SDL3 Mouse / Wheel / Keyboard / Hotkey events
   │
   ▼
[Video Decode Thread (std::jthread)]
   ├── Packet Config Merger (prepends cached SPS/PPS/VPS to IDR keyframes)
   ├── FFmpeg AVCodecContext (AV_CODEC_FLAG_LOW_DELAY)
   │     ├── Preferred: HWDevice (VA-API on Linux / D3D11VA on Windows)
   │     └── Automatic fallback: Multi-slice / low-delay SW decode (YUV420P / NV12)
   └── Latest-Frame Mailbox (1-slot AVFrame swap; counts overwritten/skipped frames)
         │
         ▼  (SDL_PushEvent wake-up)
[Main Thread (SDL3 Event & Render Loop)]
   ├── Uploads YUV420P (SDL_UpdateYUVTexture) or NV12 (SDL_UpdateNVTexture)
   │   or transfers HW surface cleanly with zero main-thread stalls
   ├── Renders letterboxed aspect-correct frame via GPU SDL_Renderer
   ├── Draws lightweight toggleable stats HUD via SDL_RenderDebugText (F3)
   └── Forwards touch/scroll/back/home/rotate/screen-off to ScrcpySession
```

## 2. Critical Correctness & Low-Latency Rules

### 2.1 Video Config Merging (`PACKET_FLAG_CONFIG`)
- `scrcpy-server` emits codec configuration packets (`is_config == true`, SPS/PPS
  for H.264, VPS/SPS/PPS for H.265) separately from IDR keyframes.
- Store the latest config bytes and **prepend them to every keyframe packet**
  before calling `avcodec_send_packet()` (mirroring `sc_packet_merger_merge`).
- Discard incoming delta frames until the first keyframe arrives after session
  start or decoder reset (`awaiting_keyframe_ = true`).

### 2.2 GOP-Safe Backpressure (Why Gaming FPS Drops Otherwise)
- **Never** drop an individual H.264/H.265 P-frame and feed the next P-frame to
  the decoder. Doing so corrupts reference pictures until the next IDR keyframe
  (up to 2 seconds later) and triggers decoder error/reset loops.
- Instead:
  1. Decode packets continuously on the dedicated decode thread.
  2. Put the resulting decoded `AVFrame` into a **single-slot latest-frame
     mailbox** (`LatestFrameMailbox`). If the renderer hasn't consumed the
     previous decoded frame yet, overwrite it cleanly (incrementing
     `skipped_frames`) — this discards *post-decode* display lag without ever
     breaking inter-frame references.
  3. Only if the *pre-decode* packet queue overflows catastrophically (e.g. >120
     packets queued), flush to the next keyframe (`awaiting_keyframe = true`)
     and coalesce a single `ResetVideo` control message.

### 2.3 FFmpeg 61–63 API Notes
- Use `avcodec_find_decoder` / `av_codec_iterate` + `avcodec_get_hw_config`
  (checking `AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX`).
- Set `ctx->flags |= AV_CODEC_FLAG_LOW_DELAY`.
- For hardware decode:
  - Set `ctx->hwaccel_flags |= AV_HWACCEL_FLAG_ALLOW_PROFILE_MISMATCH` **only
    for `AV_CODEC_ID_H264`** (avoid for H.265 where D3D11VA may mis-select
    Main10 for Main).
  - For hardware decoding, keep `thread_count = 1` (single-frame latency).
  - For software fallback, allow slice threading (`FF_THREAD_SLICE`) without
    frame threading (`FF_THREAD_FRAME`) so latency stays 1 frame while utilizing
    multi-core CPUs when tiles/slices exist; if single-slice streams exceed 16ms
    on slow CPUs, measure before enabling frame threading.
  - When transferring a hardware frame to SDL3 without direct EGL/D3D11 interop,
    use `av_hwframe_transfer_data()` into an `AV_PIX_FMT_NV12` staging frame and
    upload with `SDL_UpdateNVTexture()`.
  - Prefer direct zero-copy interop where supported:
    - Windows: D3D11VA `ID3D11Texture2D` slice → `CopySubresourceRegion` into
      SDL3's `SDL_PROP_TEXTURE_D3D11_TEXTURE_POINTER` NV12 texture.
    - Linux: VA-API `AV_PIX_FMT_DRM_PRIME` → EGL `EGL_LINUX_DMA_BUF_EXT`
      import into SDL3 OpenGL NV12 textures (`SDL_RENDER_OPENGL_NV12_RG_SHADER=1`).
- Use modern `AVChannelLayout` (`ch_layout`, `av_channel_layout_default`,
  `swr_alloc_set_opts2`) — legacy `channel_layout` / `channels` fields are
  removed in FFmpeg 7/8/9 (`libavcodec 61+`).

### 2.4 SDL3 Low-Latency Rendering & Audio
- Create the window + accelerated `SDL_Renderer` on the main thread.
- Use `SDL_SetRenderVSync(renderer, 0)` (or adaptive `-1` / configurable
  `--vsync`) for lowest gaming latency; when VSync is disabled, present on
  frame-arrival events rather than busy-spinning so CPU stays near 0% on static
  screens and hits full 60/120fps immediately during gameplay.
- Use `SDL_CreateTextureWithProperties` with `SDL_PIXELFORMAT_IYUV` (for
  `AV_PIX_FMT_YUV420P`) or `SDL_PIXELFORMAT_NV12` (for `AV_PIX_FMT_NV12`) and
  proper `SDL_Colorspace` (`SDL_COLORSPACE_BT709_LIMITED` / `BT709_FULL` /
  `BT601_*`).
- Audio playback via `SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
  &spec, nullptr, nullptr)` (48 kHz stereo `SDL_AUDIO_F32`):
  - Push decoded Opus PCM frames via `SDL_PutAudioStreamData()`.
  - Monitor `SDL_GetAudioStreamQueued()` and trim/clear only when buffered audio
    exceeds the low-latency ceiling (e.g., > 90 ms) to keep A/V sync tight
    (target ~35–50 ms) without introducing clicks.
  - Native audio never hits browser autoplay blocks and plays immediately on
    device plug-in.

## 3. Android Gaming Capture Tuning (`scrcpy-server v5.1`)

- **Resolution (`--max-size`)**: Many modern phones have 1080×2436 or QHD+
  panels (`2.6M–4.5M` pixels). `--max-size 1920` preserves true 1080p height in
  landscape (e.g. 1920×852) and cuts MediaTek/Qualcomm encoder load by 30–50%.
  Use `--preset gaming` to apply a low-latency gaming profile (`max_size=1920`,
  `max_fps=60`, `bitrate=12000000`, `max-bframes=0`, `i-frame-interval=2`).
- **Codec options (`video_codec_options`)**:
  - Always include `i-frame-interval=2` and `max-bframes=0` (`i-frame-interval=2,max-bframes=0`
    in `scrcpy-server` options — verify exact syntax supported by `CodecOption`
    parser: `i-frame-interval=2,max-bframes=0`).
  - Note: on MediaTek SoCs, keeping the physical screen on while gaming +
    mirroring doubles GPU/display thermal pressure; toggling screen-off (`Alt+O`
    in native viewer) improves sustained gaming FPS.

## 4. Browser Viewer Parity Fixes

Even when native is the primary PC viewer, `/obs` and browser mode must remain
healthy:
- Fix `web-client/src/video.ts`: never drop a single delta packet and continue
  decoding subsequent deltas; if queue pressure forces a drop, set
  `awaitingKey = true` and drop cleanly until the next keyframe (or raise the
  threshold safely so transient 60fps gaming bursts don't drop at all).
- Skip uncached WebSocket framing in `pc-bridge` when `client_count() == 0` so
  running in pure native mode pays **zero** WebSocket allocation/copy cost.
