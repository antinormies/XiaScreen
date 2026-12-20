# Repository Guidelines

XiaScreen is a low-latency, high-throughput Android-to-PC/Browser screen-copy and streaming platform engineered for a **minimum stable 1080p @ 60fps** across USB cable, Wi-Fi, and 4G/5G cellular networks, with first-class stability parity on **Linux and Windows**. It uses the unified cross-platform package/application ID **`works.dreamteam.xiascreen`** across **Windows, Linux, and Android**, integrates `genymobile/scrcpy` as a Git submodule, uses **Modern C++20** for its cross-platform low-level media/transport data plane (Linux, Windows, and Android NDK), and uses **Jev (`@typesafe-ai/sdk`, TypeScript)** as the **coding LLM's System One decision model** for autonomous engineering decisions.

## Mandatory Prompt & Plan Workflow

Whenever the user submits a long prompt (architecture, multi-part feature, investigation, or design request):

1. **Extract the prompt verbatim** into `docs/plans/<prefix>.prompt.txt` (using a short kebab-case `<prefix>`, e.g., `initial`, `webrtc-transport`, `gpu-zero-copy`).
2. **Write a comprehensive, detailed plan** into `docs/plans/<prefix>.plan.md` sharing the exact same `<prefix>`.
3. **Plan first, review first**: Present the plan for user review before beginning implementation unless the user explicitly approves proceeding.

## Project Structure

Planned multi-component workspace layout (keep native C++20 data plane, Android UI/NDK, web receiver, and dev-only LLM/Jev tooling cleanly separated):

- `docs/plans/` holds paired `<prefix>.prompt.txt` and `<prefix>.plan.md` records for every major prompt.
- `third_party/scrcpy/` is the upstream Git submodule (`https://github.com/genymobile/scrcpy.git`, Apache-2.0). **Do not edit files inside `third_party/scrcpy/` directly**; integrate via protocol adapters, build scripts, or sibling wrapper modules.
- `core/` holds the pure, OS-agnostic **C++20 shared library** compiled identically for Linux, Windows, and Android NDK (`scrcpy` wire protocol parser/serializer, lock-free ring buffers, SIMD FEC [AVX2/SSE4.2/NEON], jitter buffer/frame pacer, deterministic ABR & failover state machine, local privacy blocklist).
- `pc-bridge/` holds the lightweight **C++20 cross-OS PC daemon** (Linux + Windows via standalone `Asio` [`epoll`/`IOCP`], ADB/USB-NCM transport manager, zero-transcode WebSocket + `libdatachannel` WebRTC router, `obs-websocket` client, thin `platform/linux/` and `platform/windows/` timing/GPU-sink shims). **Do not introduce Rust.**
- `app/` holds the Android **Kotlin + Jetpack Compose** application (`app/src/main/kotlin/`, `app/src/main/res/`, `app/src/test/`, `app/src/androidTest/`) paired with its **C++20 Android NDK hot path** (`app/src/main/cpp/` linking `core/` via CMake: `AMediaCodec`, `AHardwareBuffer` GPU privacy shader, `AAudio` MMAP + `libopus`, `ADPF`, native UDP/WebRTC + NEON FEC).
- `web-client/` holds the lightweight zero-install browser receiver (TypeScript + WebCodecs + WebRTC + WebGL2/Canvas, compatible with OBS Browser Source).
- `tools/jev-advisor/` holds the **dev-time / agentic autonomy CLI** powered by **Jev (`@typesafe-ai/sdk`, TypeScript / Node.js 22+)** used by the coding LLM to resolve design, build, triage, and tradeoff decisions autonomously. **Never bundle or call Jev inside XiaScreen's runtime streaming binaries.**

## LLM + Jev Autonomy & Secret Hygiene

- **Role split**: The coding **LLM** handles reasoning, architecture, coding, and debugging; **Jev (`@typesafe-ai/sdk` — `TypeSafeClient`, `choice`, `score`, `noul`)** acts as the LLM's fast, structured System One decision model (`tools/jev-advisor/`) to settle engineering choices without blocking on user prompts.
- **Zero runtime cloud dependency**: XiaScreen's streaming binaries (`core/`, `pc-bridge/`, `app/`, `web-client/`) must run **100% locally and offline-capable** using deterministic C++20 policies (zero external AI API calls on the streaming path).
- **Never** commit `TYPESAFE_API_KEY` or any credentials to Git. Read `TYPESAFE_API_KEY` exclusively from `process.env.TYPESAFE_API_KEY` (sourced locally from an untracked `.env` or `~/.config/opencode/typesafe.env`).

## Build, Test, and Run

Once CMake, Gradle, and web/tooling modules exist:

| Command | Purpose |
| --- | --- |
| `cmake --preset linux-debug && cmake --build --preset linux-debug` | Build `core/` and `pc-bridge/` on Linux (with ASan/UBSan in debug/CI). |
| `ctest --preset linux-debug --output-on-failure` | Run C++20 unit, protocol, FEC, and chaos/reconnect tests. |
| `cmake --preset windows-release && cmake --build --preset windows-release` | Build `core/` and `pc-bridge/` on Windows (MSVC). |
| `./gradlew :app:assembleDebug` | Build the Android debug APK (including C++20 NDK `.so` via CMake). |
| `./gradlew :app:lintDebug` | Check the Android debug variant with Android Lint. |
| `./gradlew :app:testDebugUnitTest` | Run Android JVM unit tests. |
| `./gradlew :app:connectedDebugAndroidTest` | Run instrumented tests on a connected device or emulator. |

For TypeScript modules (`web-client/`, `tools/jev-advisor/`), run typecheck (`tsc --noEmit`), lint, and unit tests before commits.

## Coding Style and Naming

- **C++20 (`core/`, `pc-bridge/`, `app/src/main/cpp/`)**: Strict C++20 (`-Wall -Wextra -Werror` on GCC/Clang, `/W4 /WX` on MSVC), RAII resource handles (`std::unique_ptr` with custom deleters, `ComPtr` on Windows, zero raw owning `new`/`delete`), `std::span` for non-owning buffers, `std::jthread`, `PascalCase` types (`FramePacer`), `snake_case` functions/variables (`parse_packet_header`), and strict separation of OS-specific code inside `platform/linux/` and `platform/windows/`.
- **Kotlin / Android**: Four-space indentation (Android Studio Kotlin formatter), `PascalCase` classes (`StreamSessionState`), `camelCase` functions/properties (`startCapture`), and `snake_case` Android resources (`stream_status_label`).
- **TypeScript (`web-client/`, `tools/jev-advisor/`)**: Strict mode (`strict: true`), explicit domain schemas, and zero `any` in public interfaces.

## Testing & Cross-OS Stability Guidelines

- Use **GoogleTest / Catch2** for C++20 (`core/`, `pc-bridge/`), **JUnit + Coroutines Test** for Kotlin, **AndroidX Test** for instrumented tests, and **Vitest/Node test runner** for TypeScript.
- Run **ASan + UBSan** (and **TSan** on concurrency tests) in Linux CI and MSVC static analysis/ASan in Windows CI.
- Name test suites/cases after the subject and expected behavior (`FramePacerTest.WindowsHighResTimerHolds60Fps`, `AbrPolicyTest.CellularLossStepsDownBitrateWithoutDropping1080p60`).
- Include a regression test for every bug fix and benchmark video/transport changes against the **1080p @ 60fps** SLA on **both Linux and Windows**.

## Git, Branches, and Pull Requests

- Repository remote: `git@github-hobby:antinormies/XiaScreen.git`.
- Work on feature branches (`feat/<topic>`, `fix/<topic>`, `docs/<topic>`) and push to `origin`.
- Use short, imperative commit subjects (e.g., `Initialize repo, scrcpy submodule, and initial architecture plan`).
- In pull requests, summarize changes, link related plans (`docs/plans/<prefix>.plan.md`), list verification commands run across Linux/Windows/Android, and attach screenshots/telemetry for UI or streaming changes.
