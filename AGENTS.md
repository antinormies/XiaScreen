# Repository Guidelines

XiaScreen is a low-latency, high-throughput Android-to-PC/Browser screen-copy and streaming platform engineered for a **minimum stable 1080p @ 60fps** across USB cable, Wi-Fi, and 4G/5G cellular networks. It integrates `genymobile/scrcpy` as a Git submodule and uses **Jev (`@typesafe-ai/sdk`) in TypeScript** as its System One decision engine.

## Mandatory Prompt & Plan Workflow

Whenever the user submits a long prompt (architecture, multi-part feature, investigation, or design request):

1. **Extract the prompt verbatim** into `docs/plans/<prefix>.prompt.txt` (using a short kebab-case `<prefix>`, e.g., `initial`, `webrtc-transport`, `jev-policy-v2`).
2. **Write a comprehensive, detailed plan** into `docs/plans/<prefix>.plan.md` sharing the exact same `<prefix>`.
3. **Plan first, review first**: Present the plan for user review before beginning implementation unless the user explicitly approves proceeding.

## Project Structure

Planned multi-component workspace layout (keep production code, native tooling, and tests cleanly separated):

- `docs/plans/` holds paired `<prefix>.prompt.txt` and `<prefix>.plan.md` records for every major prompt.
- `third_party/scrcpy/` is the upstream Git submodule (`https://github.com/genymobile/scrcpy.git`, Apache-2.0). **Do not edit files inside `third_party/scrcpy/` directly**; integrate via protocol adapters, build scripts, or versioned wrapper modules.
- `app/` holds the Android Kotlin + Jetpack Compose application (`app/src/main/java/` or `app/src/main/kotlin/`, `app/src/main/res/`, `app/src/main/assets/`, `app/src/test/`, `app/src/androidTest/`).
- `pc-bridge/` holds the lightweight PC daemon/relay (ADB/`scrcpy-server` orchestrator, zero-transcode WebSocket/WebTransport/WebRTC media router, OBS/V4L2 output).
- `decision-engine/` holds the TypeScript decision service powered by **Jev (`@typesafe-ai/sdk`)** and optional local MCP server integration.
- `web-client/` holds the lightweight zero-install browser receiver (WebCodecs + WebRTC + Canvas/WebGPU renderer, compatible with OBS Browser Source).

## Decision Engine & Secret Hygiene (Jev TypeScript)

- Use `@typesafe-ai/sdk` (`TypeSafeClient`, `choice`, `score`, `noul`) on Node.js 22+ (TypeScript strict mode) for structured AI decisions (transport/ABR escalation, privacy shield gating, OBS scene/event routing, and agentic control authorization).
- Keep hot-path frame encoding/decoding (<16.6 ms per frame) deterministic and local; run Jev asynchronously on telemetry/event windows (p50 ~110–170 ms) with deterministic local fallbacks if offline or over budget.
- **Never** commit `TYPESAFE_API_KEY` or any credentials to Git. Read `TYPESAFE_API_KEY` from `process.env.TYPESAFE_API_KEY` (locally sourced from an untracked `.env` or `~/.config/opencode/typesafe.env`).

## Build, Test, and Run

Once the Gradle wrapper and modules exist, run Android checks from the project root (`./gradlew projects` lists modules):

| Command | Purpose |
| --- | --- |
| `./gradlew :app:assembleDebug` | Build the debug APK. |
| `./gradlew :app:lintDebug` | Check the debug variant with Android Lint. |
| `./gradlew :app:testDebugUnitTest` | Run local JVM unit tests. |
| `./gradlew :app:connectedDebugAndroidTest` | Run instrumented tests on a connected device or emulator. |

For TypeScript modules (`decision-engine/`, `web-client/`), run typecheck (`tsc --noEmit`), lint, and unit tests before commits.

## Coding Style and Naming

- **Kotlin / Android**: Four-space indentation (Android Studio Kotlin formatter), `PascalCase` classes (`StreamSessionState`), `camelCase` functions/properties (`startCapture`), and `snake_case` Android resources (`stream_status_label`).
- **TypeScript**: Strict mode (`strict: true`), explicit domain schemas, zero `any` in public interfaces, and unit-tested fallback logic around all Jev calls.

## Testing Guidelines

- Prefer JUnit + Coroutines Test for Kotlin logic tests, AndroidX Test for device/instrumented tests, and Vitest/Node test runner for TypeScript decision logic.
- Name test classes after the subject (`BitratePolicyTest`, `PrivacyDecisionEngineTest`) and describe expected behavior in test names (`cellularPacketLossTriggersBitrateStepDown`).
- Include a regression test for every bug fix and benchmark any video/transport change against the **1080p @ 60fps** target SLA.

## Git, Branches, and Pull Requests

- Repository remote: `git@github-hobby:antinormies/XiaScreen.git`.
- Work on feature branches (`feat/<topic>`, `fix/<topic>`, `docs/<topic>`) and push to `origin`.
- Use short, imperative commit subjects (e.g., `Initialize repo, scrcpy submodule, and initial architecture plan`).
- In pull requests, summarize changes, link related plans (`docs/plans/<prefix>.plan.md`), list verification commands run, and attach screenshots/telemetry for UI or streaming changes.
