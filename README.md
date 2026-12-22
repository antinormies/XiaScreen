# XiaScreen (`works.dreamteam.xiascreen`)

Low-latency, encrypted **Android → Linux / Windows / Browser / OBS** screen-sharing receiver engineered in **Modern C++20** and **Android Kotlin/Compose** for a minimum **1080p @ 60fps** stream with optional synced 48 kHz Opus playback audio — **100% local, zero runtime cloud APIs, no Developer options or ADB required for normal sharing**.

## Quickstart (Consumer Mode — No Developer Options / No ADB)

### 1. Build `xiascreen` on PC

**Linux (requires OpenSSL; optional SDL3 + FFmpeg for native viewer, `libusb-1.0` for USB AOA, `libqrencode` for QR codes):**
```bash
cmake --preset linux-release
cmake --build --preset linux-release -j"$(nproc)"
ctest --preset linux-release --output-on-failure
```

**Windows (MSVC Developer Prompt / Visual Studio):**
```powershell
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release --output-on-failure
```

### 2. Verify Readiness & Start Direct Consumer Mode
```bash
./build/linux-release/pc-bridge/xiascreen --doctor
./build/linux-release/pc-bridge/xiascreen
```

Default startup runs in **Consumer Direct Mode** without requiring `adb` or `scrcpy-server`:
- Generates a persistent ECDSA P-256 TLS 1.3 PC identity and displays a **one-time, short-lived (120s) QR pairing invitation** in the terminal and at the strictly loopback-only pairing dashboard: `http://127.0.0.1:8765/pair` (enforces loopback remote peer, loopback `Host`, and same-origin/CSRF checks; `/ws` also blocks cross-origin browser hijacking).
- Keeps the browser viewer (`http://127.0.0.1:8765`), OBS clean source (`http://127.0.0.1:8765/obs`), and health API (`http://127.0.0.1:8765/health`) bound strictly to PC loopback by default.
- Listens for authenticated **TLS 1.3** phone connections on port `18766` (override with `--direct-host` / `--direct-port`).
- **Targeted USB Open Accessory (AOA) is opt-in and never blanket-probes arbitrary USB devices.** List attached USB devices safely (descriptor-only, zero vendor control transfers) and target only your specific phone:
  ```bash
  ./build/linux-release/pc-bridge/xiascreen --list-usb
  ./build/linux-release/pc-bridge/xiascreen --aoa <bus>:<address>
  ```
  XiaScreen matches the selected physical USB bus + port topology after AOA re-enumeration so unrelated USB devices are never touched.

### 3. Pair & Share From the Android App (No Developer Options)

Build an installable Android APK with JDK 17 and Android SDK Platform 37.1:
```bash
./gradlew :app:assembleDebug
```
On Windows, use `gradlew.bat :app:assembleDebug`.

1. **Pair your PC once (Wi-Fi or direct USB AOA):**
   - Open **XiaScreen** on your phone, select **Wi-Fi** or **USB cable**, and tap **Scan PC QR code** (camera permission requested only when chosen) or **Enter code manually** (no camera needed).
   - **USB AOA first-time pairing** works completely over the targeted USB accessory cable without requiring Wi-Fi, local network permission, or ADB.
   - The phone pins the PC's exact **SHA-256 X.509 certificate fingerprint** over **TLS 1.3** (no trust-all callbacks) and displays a **6-digit mutual verification code**.
   - Confirm the 6-digit code matches and explicitly approve on your PC (`http://127.0.0.1:8765/pair` or **Alt+Y** in the native window — never auto-approved).
   - Turn on **Remember this PC** only if you want persistent trust (encrypted on Android with Android Keystore AES-256-GCM and excluded from cloud/device backups). Otherwise trust stays **session-only**: it is never saved to disk, expires after **120 seconds** if unused, allows only a brief **15-second** reconnect grace window during an unexpected mid-stream network interruption (while the active stream's Android authorization remains live), and is **revoked immediately** (0s grace) on Stop, Forget, PC disconnect, or app exit without resurrecting any prior persistent entry. Use **Forget** on the phone or PC (`--forget <id>` / `--forget-all`) at any time.
2. **Start screen sharing:**
   - **Wi-Fi**: Join the same local Wi-Fi network, allow local network permission on Android 17 if prompted, tap **Start sharing**, and approve Android's screen-sharing dialog (choose **one app** or **entire screen** on Android 14+).
   - **USB cable**: Connect a USB data cable, start `xiascreen --aoa <bus>:<address>` on your PC, and confirm the XiaScreen USB accessory prompt (AOA data channel carrying the same pinned TLS 1.3 stream). If a phone does not support AOA, you may explicitly opt in to **USB tethering network fallback** in USB setup (carrier data charges may apply; XiaScreen requires a verified USB transport/interface — rejecting plain Ethernet and Wi-Fi — and binds strictly to that USB network).
   - **Optional playback audio**: Enable **Share playback audio** (Android 10+ `AudioPlaybackCapture` encoded to 48 kHz stereo Opus; never falls back to microphone audio; defaults to video-only if denied).
   - **Stop anytime**: Tap **Stop sharing** in the persistent Android foreground notification or inside the app. Consumer mode provides view-only screen sharing without remote touch, shell, or accessibility privileges.

## Live Wi-Fi Quality, Version, Band & Stream Quality Policy

XiaScreen reads real Android `NetworkCapabilities` / `WifiInfo` telemetry without requesting location permissions or collecting network names (SSID/BSSID). **Wi-Fi generation (Wi-Fi 4 / 5 / 6 / 7)** and **frequency band (2.4 GHz / 5 GHz / 6 GHz)** are tracked and displayed separately, alongside signal strength (dBm) and transmit link speed estimate (Mbps). Unknown telemetry stays unknown and is gated conservatively.

| Link condition | Available Wi-Fi presets | Notes |
| --- | --- | --- |
| **Poor / Unknown Wi-Fi** | **360p**, **480p** (up to 30 fps) | Conservative floor when RSSI < -75 dBm, tx link < 15 Mbps, or band/signal unavailable. |
| **Fair Wi-Fi** | **360p**, **480p**, **720p** (up to 30 fps) | Smooth fallback tiers without trapping users. |
| **Good 5/6 GHz** or **Strong/Good 2.4 GHz** | Up to **1080p @ 60 fps** (plus 360p/480p/720p) | **2K @ 60 fps is disabled on 2.4 GHz** and non-strong 5/6 GHz links. |
| **Strong 5 GHz or 6 GHz** (RSSI >= -65 dBm & tx >= 100 Mbps) | Up to **2K (1440p) @ 60 fps**, 1080p/720p up to 120 fps | Hardware encoder & source display limits still apply. |
| **USB cable** | **Independent of Wi-Fi**, including **2K** and **4K (2160p)** | Subject to source display, hardware encoder, and PC ceilings. **4K is USB-only.** |

- All quality and frame-rate pickers enforce **source display + hardware encoder + PC limits + live Wi-Fi link** in both directions (no bypass via **Native** or **Auto**), and **recheck live Wi-Fi at submission time**.
- If Wi-Fi degrades mid-session, XiaScreen warns you, keeps the active stream running until a new valid preset is confirmed, and offers one-tap safe Wi-Fi pairs (360p/480p/720p) so you are never trapped.

## PC Viewer Options & Hotkeys

In direct mode the PC starts listening automatically. Use **Phone Capture** in Studio, the browser viewer, or the local [pairing page](http://127.0.0.1:8765/pair) to manage the listener. The native viewer also supports these shortcuts.

| Action | Native shortcut | Effect |
| --- | --- | --- |
| Connect | Alt+C | Open the phone listener and issue a new invitation if it was off. Tap **Start sharing** on Android. |
| Check connection | Alt+K | Check whether the listener is off, waiting for a phone, connected and waiting for video, or receiving video. |
| Reconnect | Alt+R | Restart the listener so an interrupted phone can retry while its sharing authorization is valid. |
| Disconnect | Alt+D | End the phone session, stop listening and clear temporary trust. Remembered phones stay paired. |

Disconnect leaves the local viewer and Studio running. To accept another phone, choose **Connect**. If the phone's authorization has expired, pair again as needed and approve sharing on Android.

- `--viewer <auto|native|browser|both>`: Native SDL3 + FFmpeg hardware-accelerated viewer (VA-API / D3D11VA with CPU fallback) or browser/OBS listener.
- `--codec <h264|h265>`, `--bitrate <bps>`, `--max-size <px>`, `--max-fps <fps>`, `--no-audio`, `--wifi-buffer-ms <0..150>`.
- The native and browser viewers keep controls, connection messages and live statistics in a right sidebar. Press **F3** to hide or restore it. Launch the native viewer with `--no-hud` to start with the sidebar hidden.
- In the native window, **M** toggles mute, **F11 / Alt+Enter** toggles fullscreen, and **Alt+Y / Alt+N** approves or rejects phone pairing.
- Open the [browser viewer](http://127.0.0.1:8765) for interactive controls or use the [clean OBS source](http://127.0.0.1:8765/obs) for video alone. Add `?stats=1` to the OBS URL for a separate statistics panel.

## Integrated PC Studio (`stream-template/` + `xiascreen-studio`)

XiaScreen integrates [`stream-template/`](stream-template/) (Git submodule `git@github.com:antinormies/stream-template.git`) as a unified PC broadcasting studio combining **mobile screen capture**, **camera with MediaPipe background cutout**, **custom backgrounds**, **Live2D avatar**, **audio mixing**, and **TLS-verified RTMPS livestreaming** inside one desktop app. The desktop app presents **two independent preview panes**: a **Phone Preview** (XiaScreen mobile capture only) and a **Camera + Avatar Preview** (the VTuber program). The two are never composited into the same frame.

- **Separate previews, one app**:
  - **Phone Preview** displays only the XiaScreen phone stream in its own pane. It never includes camera, background, or Live2D overlays and is local-only: it is not sent to RTMPS, not mixed into program audio, and hidden in `F12` clean OBS mode.
  - **Camera + Avatar Preview** displays the stream-template program composition: webcam + MediaPipe background replacement/blur + selected background + Live2D avatar. This is the frame sent to livestream platforms and captured by OBS in `F12` streaming mode. The preview is rendered locally at full device-pixel resolution (HiDPI aware) instead of upscaling low-res IPC preview frames, with a **WebGPU** camera cutout compositor (`gpu-person.ts`), **WebGL2** Live2D avatar (GPU), and GPU-rasterized canvas layers; fallback to Canvas2D is automatic when WebGPU is unavailable. Electron enables `WebGPU`, `CanvasOopRasterization`, GPU rasterization, zero-copy and ignores the GPU blocklist at startup.
- **Isolated C++20 media pipeline (`pc-bridge/xiascreen-studio`)**: Subscribes to XiaScreen's local compressed `/ws` phone stream over loopback (requiring `appId` + `mode === "direct"` health match and `stdin.write()`/`drain` backpressure), decodes phone video/audio natively (VA-API / D3D11VA hardware preference with software fallback), emits two separate preview streams (`PreviewFrame` for the Camera + Avatar program, `PhonePreviewFrame` for the phone-only pane), composites Background + Camera cutout + Live2D layers directly in YUV420P/NV12 with cached static overlays plus main-thread SDL3 native YUV GPU previews (with automatic CPU `libswscale` fallback), mixes independent 48 kHz Mic + TTS program audio (phone audio stays muted/local-only), and encodes H.264 (hardware-first VA-API/NVENC/QSV/AMF/MF with `libx264` fallback) + AAC to `libavformat` FLV/RTMPS with certificate + hostname verification and redacted FFmpeg logs. In Studio runtime the native program preview stream is disabled (`programPreviewEnabled=false`) because the Electron GPU preview is the visible Camera + Avatar view; the helper still emits the separate phone preview stream and encodes the RTMPS program.
- **One-app launch**:
  ```bash
  # 1. Build native C++20 binaries (`xiascreen` + `xiascreen-studio`)
  cmake --preset linux-release -DFETCHCONTENT_UPDATES_DISCONNECTED=ON
  cmake --build --preset linux-release -j2

  # 2. Install & build Electron studio UI (first time or after UI edits)
  npm --prefix stream-template ci
  npm --prefix stream-template run build

  # 3. Launch the integrated studio (auto-manages local no-ADB xiascreen & xiascreen-studio)
  ./scripts/run-studio.sh
  ```
- **Binary discovery order**: `XIASCREEN_BIN` / `XIASCREEN_STUDIO_BIN` env vars -> `build/{linux,windows}-{release,debug}/pc-bridge/` -> packaged `resourcesPath/bin`. When native binaries are absent, `stream-template` gracefully falls back to standalone camera/background/avatar mode.
- **Privacy & livestream security**:
  - Pairing QR, 6-digit SAS approval, paired phone management, and USB AOA selection stay strictly inside the private sidebar and are **never** composited into the program feed or OBS output (`F12`).
  - Phone disconnects or stops immediately clear the Phone Preview pane (neutral placeholder) so a stale mobile screen never lingers.
  - Stream keys and RTMPS destinations travel **only** just-in-time over private anonymous pipes to `xiascreen-studio` — never in CLI flags, environment variables, logs, `localStorage`, or chat/AI/TTS payloads. Optional persistence uses Electron `safeStorage` (real OS keychain only; Linux `basic_text` fallback is treated as unavailable) in an encrypted V2 bundle covering both destination URL and stream key, bound to exact destination reuse with zero cleartext disk fallback.
  - Going live requires explicit two-step confirmation showing the redacted destination (`rtmps://host/<redacted>`), program resolution/orientation (16:9 landscape or 9:16 portrait), and encoder. `1080p @ 60 fps` is a tested synthetic/loopback target, not an operational guarantee; actual live throughput depends on host GPU/CPU and upstream network.
- **Preserved standalone workflows**: Standalone `xiascreen` native SDL3 viewer, browser viewer (`http://127.0.0.1:8765`), OBS Browser Source (`http://127.0.0.1:8765/obs`), and standalone `stream-template` OBS Window Capture (`F12`) all remain intact.
- **Cross-repo Git workflow**: Keep active work on matching feature branches (for example `feat/stream-studio`) in both repos. Commit inside `stream-template/` first, then update the parent `XiaScreen` submodule gitlink pin alongside parent changes.

## Advanced ADB Compatibility Mode (Explicit Opt-In)

If you explicitly need remote PC touch/keyboard control via `scrcpy`, run PC with `--adb` (after building `scrcpy-server` with `./scripts/build-scrcpy-server.sh`) and enable **Advanced ADB mode** under Android **Settings**:
```bash
./build/linux-release/pc-bridge/xiascreen --adb
```
- Prefer an authorized USB cable or Android 11+ **TLS Wireless debugging** paired through Android Settings (`adb pair` / `adb connect`).
- Legacy unencrypted `adb tcpip 5555` auto-handoff and hotkeys have been removed for security.

## Repository Layout
- [`core/`](core/) — OS-agnostic C++20 library (`DirectProtocol` binary framing, `scrcpy v5.1` demuxer, `ControlMessage` codec, RFC 6455 WS wire, lock-free SPSC ring buffer, reconnect watchdog).
- [`pc-bridge/`](pc-bridge/) — Cross-OS C++20 `xiascreen` receiver (OpenSSL TLS 1.3 identity/pinning & pairing store, `libqrencode` QR renderer, `libusb-1.0` USB AOA host, native SDL3 + FFmpeg viewer, embedded `web-client`, optional `--adb` backend) and `xiascreen-studio` native compositor/mixer/RTMPS pipeline.
- [`stream-template/`](stream-template/) — Electron + TypeScript PC studio UI submodule (draggable scene editor, MediaPipe camera cutout, Live2D avatar, live chat AI/TTS, private XiaScreen pairing/mixer/RTMPS controls).
- [`app/`](app/) — Android Kotlin + Jetpack Compose app (`MediaProjection` foreground service, hardware `MediaCodec` surface video encoder, optional `AudioPlaybackCapture` Opus encoder, pinned TLS 1.3 Wi-Fi/AOA/USB-net transports, live Wi-Fi link policy).
- [`web-client/`](web-client/) — TypeScript WebCodecs (`VideoDecoder` + `AudioDecoder` + Web Audio) receiver bundled directly into `xiascreen`.
- [`third_party/scrcpy/`](third_party/scrcpy/) — Upstream `genymobile/scrcpy` v5.1 Git submodule (**read-only**).
- [`docs/plans/`](docs/plans/) — Paired prompt & implementation plans including [`safer-streaming.plan.md`](docs/plans/safer-streaming.plan.md), [`wifi-sharing.plan.md`](docs/plans/wifi-sharing.plan.md), and [`stream-studio.plan.md`](docs/plans/stream-studio.plan.md).
