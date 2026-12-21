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

- `--viewer <auto|native|browser|both>`: Native SDL3 + FFmpeg hardware-accelerated viewer (VA-API / D3D11VA with CPU fallback) or browser/OBS listener.
- `--codec <h264|h265>`, `--bitrate <bps>`, `--max-size <px>`, `--max-fps <fps>`, `--no-audio`, `--wifi-buffer-ms <0..150>`.
- Native window hotkeys: **F3** stats HUD, **M** mute, **F11 / Alt+Enter** fullscreen, **Alt+Y / Alt+N** approve/reject pending phone pairing.
- Browser viewer: `http://127.0.0.1:8765` (with live stats & audio controls) and `http://127.0.0.1:8765/obs` (overlay-free OBS Browser Source; add `?stats=1` for standalone monitor mode).

## Advanced ADB Compatibility Mode (Explicit Opt-In)

If you explicitly need remote PC touch/keyboard control via `scrcpy`, run PC with `--adb` (after building `scrcpy-server` with `./scripts/build-scrcpy-server.sh`) and enable **Advanced ADB mode** under Android **Settings**:
```bash
./build/linux-release/pc-bridge/xiascreen --adb
```
- Prefer an authorized USB cable or Android 11+ **TLS Wireless debugging** paired through Android Settings (`adb pair` / `adb connect`).
- Legacy unencrypted `adb tcpip 5555` auto-handoff and hotkeys have been removed for security.

## Repository Layout
- [`core/`](core/) — OS-agnostic C++20 library (`DirectProtocol` binary framing, `scrcpy v5.1` demuxer, `ControlMessage` codec, RFC 6455 WS wire, lock-free SPSC ring buffer, reconnect watchdog).
- [`pc-bridge/`](pc-bridge/) — Cross-OS C++20 `xiascreen` receiver (OpenSSL TLS 1.3 identity/pinning & pairing store, `libqrencode` QR renderer, `libusb-1.0` USB AOA host, native SDL3 + FFmpeg viewer, embedded `web-client`, optional `--adb` backend).
- [`app/`](app/) — Android Kotlin + Jetpack Compose app (`MediaProjection` foreground service, hardware `MediaCodec` surface video encoder, optional `AudioPlaybackCapture` Opus encoder, pinned TLS 1.3 Wi-Fi/AOA/USB-net transports, live Wi-Fi link policy).
- [`web-client/`](web-client/) — TypeScript WebCodecs (`VideoDecoder` + `AudioDecoder` + Web Audio) receiver bundled directly into `xiascreen`.
- [`third_party/scrcpy/`](third_party/scrcpy/) — Upstream `genymobile/scrcpy` v5.1 Git submodule (**read-only**).
- [`docs/plans/`](docs/plans/) — Paired prompt & implementation plans including [`safer-streaming.plan.md`](docs/plans/safer-streaming.plan.md) and [`wifi-sharing.plan.md`](docs/plans/wifi-sharing.plan.md).
