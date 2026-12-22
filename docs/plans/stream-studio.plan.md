# XiaScreen Stream Studio Integration Plan (Revalidated: Separate Phone and Camera+Avatar Views)

## Source Prompt (verbatim, `docs/plans/stream-studio.prompt.txt`)

> I need you to add this git@github.com:antinormies/stream-template.git as submodule. That is my another project which display the camera and avatar via electron. I want you to add that submodule as part of this project which relevant. This project can add mobile screen capture stabily, show camera, add background, and connect to lviestream platform under same pc app. If it able to make changes to this project repo and that project repo simultaneously, it is better.

## Revalidation Correction (2026-12-22)

The previous generated revision of this plan ("native_isolated") drifted from the user's
requirement: it composited **Background + Phone + Camera + Live2D Avatar** into one
shared program frame, with draggable Phone/Camera/Avatar layers and scene presets that
mixed them. The user rejected that product behavior:

> "the phone and the camera + vtuber are supposed to be in separate view preview. both should not in the same frame"

Corrected interpretation, which supersedes the old merged-scene design:

1. **Two independent preview views in one Electron app (`stream-template/`)**:
   - **Phone Preview** shows only the XiaScreen mobile screen capture stream.
     It never contains camera, background, Live2D avatar, or VTuber overlays.
   - **Camera + Avatar Preview (Program)** shows the stream-template composition:
     webcam capture with MediaPipe background replacement/blur, selected background,
     and Live2D avatar. It never contains the phone screen.
   - Both views live under the same PC app (`XiaScreen Studio`), but in separate panes;
     neither is composited into the other's frame.
2. **Mobile screen capture** remains XiaScreen's direct consumer receiver
   (`xiascreen`, pinned TLS 1.3, no ADB by default, optional explicitly targeted USB AOA)
   with pairing QR / 6-digit code / paired-phone controls in the private sidebar.
3. **Camera + background + avatar** remain stream-template's existing Electron
   features (camera capture, MediaPipe selfie segmentation, background replace/blur,
   Live2D avatar, chat AI/TTS).
4. **Livestream (RTMPS)** broadcasts the **Camera + Avatar program view only**
   (camera + MediaPipe background + background image + Live2D avatar + mic/TTS audio).
   The Phone Preview is local-only and is not included in the program frame, program
   audio, RTMPS output, or F12 clean OBS capture. The phone audio bus is kept muted
   and out of the program mix.
5. **Separate preview delivery**: the native C++20 helper emits two independent
   preview frame streams over private stdio:
   - `PreviewFrame` = composed Camera + Avatar program frame (program canvas).
   - `PhonePreviewFrame` = phone-only scaled preview frames from the native decoder
     (phone canvas in the separate Phone Preview pane).
6. **Preserved workflows/security**: standalone `stream-template` mode, standalone
   `xiascreen` native/browser/OBS viewers, RTMPS TLS verification, secret handling
   (stream keys only just-in-time over private stdin pipes; `safeStorage`-only
   persistence; no secrets in argv/env/logs/localStorage/LLM), and `F12` clean capture
   remain intact. `F12` streaming mode shows only the Camera + Avatar program view.

## Architecture

```
Android Phone (XiaScreen app, MediaProjection + MediaCodec + optional Opus)
  |  pinned TLS 1.3 (Wi-Fi LAN or explicit targeted USB AOA; no ADB by default)
  v
xiascreen local receiver (127.0.0.1, loopback HTTP/WS)
  |                                   \
  | pairing/status admin UI            \  phone WS compressed envelopes
  v                                     v
Electron Main (stream-template/)     C++20 xiascreen-studio helper
  - receiver supervision/status        - decodes phone video/audio natively (HW-first)
  - safeStorage-only stream keys       - emits PhonePreviewFrame (phone-only RGBA preview)
  - private stdio pipe to helper       - receives camera/background/avatar RGBA overlays
  - IPC to renderer                    - composites ONLY Background + Camera + Avatar
                                       - mixes program audio (mic + TTS; phone muted)
                                       - encodes H.264 + AAC -> TLS-verified RTMPS
  |
  v
Electron Renderer (Studio UI)
  - Pane 1: Phone Preview canvas (PhonePreviewFrame only; placeholder when idle)
  - Pane 2: Camera + Avatar Preview canvas (program PreviewFrame / local compositor)
  - Side menu (replaces a top menu bar so the window stays clean when shared); each
    item opens one hideable panel, grouped by function:
    Sources (Android, Camera, Avatar), Program (Scene, Audio),
    Assistant (Chat AI, Voice), Output (Livestream, Monitor)
  - Android menu holds every phone connection, pairing and USB control
  - F12/Streaming mode: Camera + Avatar program view only (clean OBS capture)
```

## Implementation Requirements

- **`stream-template` submodule** stays on branch `feat/stream-studio`, URL
  `git@github.com:antinormies/stream-template.git`; parent `XiaScreen` branch
  `feat/stream-studio`; changes span both repositories.
- **Renderer UI split** in `stream-template/src/renderer/`:
  - `#stage` contains two distinct panes: Phone Preview (`#phone-pane` with
    `#phone-preview-canvas`) and Camera + Avatar Preview (`#program-pane` with
    `#studio-program`).
  - Remove Phone from the `#program-frame` scene and from Program & Scene layer
    controls/presets; Program & Scene only controls camera/avatar/background.
  - Phone Capture section retains Connect/Reconnect/Check connection/Disconnect,
    USB AOA scan/apply, and private pairing QR/pending/paired devices; remove phone
    scene-layer controls from it (no phone-in-program compositing).
  - Audio Mixer removes the Phone bus from the program UI; phone audio never enters
    the broadcast mix.
  - Default program scene: phone hidden; Camera + Avatar visible (camera full-frame,
    avatar layer restored like original stream-template).
  - F12 streaming/OBS mode hides sidebar, title bar, pane chrome, and Phone Preview,
    showing only Camera + Avatar program output sized to the program preset.
- **C++20 native studio helper** (`pc-bridge/src/studio/`):
  - Add `PhonePreviewFrame` protocol frame type (`0x14`) and
    `encode_phone_preview_frame_rgba(...)` using the same bounded preview payload
    format as `PreviewFrame`.
  - Decode phone normally (existing privacy/stale/keyframe handling) and keep a
    refcounted latest decoded phone frame; emit phone-only scaled RGBA preview
    frames on the preview cadence with 1-in-flight `phone_preview_ack` flow control
    (independent of program preview ACK; both reset on `preview_attach`).
  - Emit `{"type":"phone_preview_clear"}` on disconnect/state reset/stale cutoff.
  - Program compositor/broadcaster must never include the phone layer in Studio
    runtime: renderer always sends `scene.phone.visible=false`; broadcast output is
    Camera + Avatar only.
  - Keep existing `StudioCompositor` phone-layer capability internally for unit
    tests/standalone native pipeline compatibility, but Studio runtime disables it.
- **Electron main/preload/IPC**:
  - `StudioFrameType.PhonePreviewFrame = 0x14` in shared protocol.
  - `StudioProcessManager`: parse phone preview frames, separate `lastPhonePreviewSeq`,
    `ackPhonePreview(seq)`, and reset ACK debt in `reattachPreview`.
  - Main process forwards `studio:phone-preview` / `studio:phone-preview-clear`
    IPC and handles `studio:phone-preview-ack`.
  - Preload exposes `onStudioPhonePreview`, `onStudioPhonePreviewClear`,
    `studioPhonePreviewAck`.
- **Renderer client** (`studio-client.ts`):
  - Draw `PhonePreviewFrame` into `#phone-preview-canvas` (separate canvas) with
    placeholder "Waiting for phone video" when no frames; clear on process exit,
    disconnect, or `phone_preview_clear`.
  - Keep real phone stats on Studio Monitor Phone card (native decoded FPS/width/
    height/state) from engine stats.
  - Program preview canvas continues drawing only Camera + Avatar preview frames.
  - Push `scene.phone.visible=false` always; remove phone transform/layer handlers.
- **Docs**: update `README.md` and `stream-template/README.md` to state the two
  separate previews and that RTMPS streams Camera + Avatar only.
- **Verification**:
  - C++ tests: protocol round-trip includes PhonePreviewFrame; add test that phone
    stream produces phone-only PhonePreviewFrame pixels while program preview does
    not contain the phone (runtime scene phone hidden); full `ctest` suite passes.
  - Web: `npm --prefix web-client run typecheck/test/build` passes.
  - Studio: `npm --prefix stream-template run typecheck/test/build` passes.
  - Launch `./scripts/run-studio.sh`; verify two separate preview panes, phone
    preview shows placeholder when idle and frames when a phone/synthetic stream
    connects, camera+avatar preview shows camera/avatar only, F12 shows program-only.

## Revalidation Verification (2026-12-22)

- `cmake --build --preset linux-release -j2`: succeeded.
- `ctest --preset linux-release --output-on-failure -j2`: **100/100 passed**, including
  `StudioProtocolTest.RoundTripsFramesValidatesRtmpsAndRedactsSecrets` (PhonePreviewFrame
  round-trip) and `StudioPipelineTest.PhonePreviewIsSeparateFromCameraAvatarProgram`
  (phone preview contains bright synthetic phone pixels while the Camera + Avatar
  program preview does not).
- `npm --prefix web-client run typecheck && npm --prefix web-client test && npm --prefix web-client run build`:
  passed (15/15 tests).
- `npm --prefix stream-template run typecheck && npm --prefix stream-template test && npm --prefix stream-template run build`:
  passed (16/16 tests; PhonePreviewFrame decode + default scene phone-hidden assertions).
- Live Electron validation via DevTools protocol:
  - UI shows **PHONE PREVIEW** pane (placeholder "Waiting for phone video") and a
    separate **CAMERA + AVATAR PREVIEW** pane with the real program preview.
  - Camera start works (`HD Camera · 1280×720`, MediaPipe model ready, avatar ready).
  - Sidebar (before the grouped side menu) exposed Camera, Background & Effect, Avatar, Camera + Avatar Scene,
    Livestream (RTMPS), Streaming, Phone Capture in a discoverable order.
  - F12 / Streaming mode hides sidebar and Phone Preview, shows only the Camera +
    Avatar program frame; `PreviewTransform` now preserves normalized camera/avatar
    layout across window/streaming resizes (fixed resize math in `view.ts`).
- HD preview / GPU acceleration validation (2026-12-22):
  - Electron startup enables `WebGPU,CanvasOopRasterization`, GPU rasterization,
    zero-copy and ignores the GPU blocklist; on this Wayland/Intel machine
    `navigator.gpu.requestAdapter()` succeeds and the renderer reports
    `data-camera-preview="webgpu"`.
  - Local camera/avatar preview canvases are rendered at device-pixel ratio
    (DPR 1.75 here): camera output backing 1920×1080, background canvas 947×532
    for a 541×304 CSS pane, Live2D avatar canvas 945×532.
  - WebGPU person compositor verified with Chromium fake camera: effect `none`
    produced the full upright crisp test image; effect `replace` applied the
    MediaPipe cutout via WebGPU, and the UI remained responsive with stable memory.
  - Fixed camera render loop starvation by yielding to the event loop each frame
    (`setTimeout(0)`), and fixed camera FPS to report real frames per second.
  - Studio Monitor Preview card now shows measured local GPU preview FPS and
    `webgpu camera + webgl2 avatar` in preview mode; `programPreviewEnabled=false`
    stops the native helper from emitting unused low-res program preview frames.
  - Avatar outer frame now uses the exact Live2D asset aspect (`moc3` canvasinfo
    1.0×1.40289 → aspect 0.7128): `PreviewTransform.setAspect(assetW/assetH)` before
    restore, aspect-locked `setNormalizedRect`, and avatar layer/shape at 217×304 CSS
    (0.7138) with canvas backing 380×532 at DPR 1.75; layout presets and reset keep
    the asset aspect, and the native scene gets the same precise normalized rect.
