# XiaScreen (`works.dreamteam.xiascreen`)

Low-latency, plug-and-play **Android → Linux / Windows / Browser / OBS** screen-copy listener engineered in **Modern C++20** for a minimum **1080p @ 60fps** stream with synced 48 kHz Opus audio — **100% local, zero runtime cloud APIs, $0/month**.

## MVP `v0.1` Quickstart (Plug-and-Play)

### 1. Build `scrcpy-server` v5.1 (read-only submodule) & `xiascreen`

**Linux:**
```bash
./scripts/build-scrcpy-server.sh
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

### 2. Verify Readiness & Start Always-Listen Mode
```bash
./build/linux-release/pc-bridge/xiascreen --doctor
./build/linux-release/pc-bridge/xiascreen
```

1. Open **`http://127.0.0.1:8765`** in Chrome/Edge (interactive viewer + 1-click **Switch to Wi-Fi**), **OR** add **`http://127.0.0.1:8765/obs`** once as an **OBS Browser Source** (stays permanently alive).
2. Plug in your Android phone via USB cable (USB Debugging enabled).
3. Native 1080p+ video and 48 kHz stereo Opus audio appear automatically within ~2 seconds. Unplugging and replugging USB auto-recovers without refreshing OBS.
4. For a dedicated 16:9 canvas regardless of phone aspect ratio, pass `--virtual-display 1920x1080`.

## Android companion

The companion provides setup instructions and live diagnostics for the PC listener. Build it with JDK 17 and Android SDK Platform 37.1, then install it on an Android 10 or newer device with USB debugging authorized.

```bash
./gradlew :app:assembleDebug
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

On Windows, use `gradlew.bat :app:assembleDebug`. If ADB lists several devices, pass `-s <device>` to the install command.

Start the PC listener and open XiaScreen on the same phone. The listener maps the phone’s `127.0.0.1:18765/status` to a separate, read-only status endpoint on the PC through ADB reverse. The browser viewer and its controls use the regular PC listener port. Use **Switch to Wi-Fi** in the PC viewer for wireless handoff.

If the companion cannot reach the PC, check that ADB sees the authorized phone and run `adb reverse --list` for that device. The bridge reports a conflict if another program already owns `tcp:18765`. Resolve the mapping with the program that created it, then reconnect and retry.

See the [Android design](docs/design/android/README.md) and the [selected Jetpack and Android skills](docs/design/android/jetpack-skills.md).

## Repository Layout
- [`core/`](core/) — OS-agnostic C++20 library (`scrcpy v5.1` zero-copy demuxer, `ControlMessage` codec, RFC 6455 WS wire, lock-free SPSC ring buffer, deterministic reconnect watchdog).
- [`pc-bridge/`](pc-bridge/) — Cross-OS C++20 `xiascreen` daemon (standalone `Asio` `epoll`/`IOCP`, Linux `timerfd` & Windows `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`/MMCSS shims, `adb track-devices` Always-Listen hot-plug, embedded `web-client`).
- [`app/`](app/) — Android companion in Kotlin and Jetpack Compose.
- [`web-client/`](web-client/) — TypeScript WebCodecs (`VideoDecoder` + `AudioDecoder` + Web Audio) receiver bundled directly into `xiascreen` (`pc-bridge/generated/embedded_web_client.hpp`).
- [`third_party/scrcpy/`](third_party/scrcpy/) — Upstream `genymobile/scrcpy` v5.1 Git submodule (**read-only**).
- [`tools/jev-advisor/`](tools/jev-advisor/) — **Dev-time only** TypeScript CLI (`@typesafe-ai/sdk`) used by the coding LLM as its System One decision model (never shipped in XiaScreen runtime binaries).
- [`docs/plans/initial.plan.md`](docs/plans/initial.plan.md) — Full architecture, cross-OS Linux/Windows stability plan, MVP `v0.1` criteria, and Phases 2–5 roadmap.
