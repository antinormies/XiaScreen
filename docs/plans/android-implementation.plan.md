# Implement the XiaScreen Android companion

[Implementation request and follow-up](android-implementation.prompt.txt) · [Reviewed Android plan](validation-android.plan.md#android-design-for-review) · [Reviewed screens and components](../design/android/README.md)

## Deliverable

Build the native Android companion for the existing XiaScreen PC listener. Give users USB and Wi-Fi setup guidance, automatic connection detection, a truthful live summary, stream diagnostics, retry and preferences. Use the reviewed screens for layout, component states and wording. Screen capture and streaming continue to run through the existing PC listener and scrcpy.

## Work order

1. **Build the app.** Create a Kotlin DSL Gradle project with the Gradle 9.6.0 wrapper, Android Gradle Plugin 9.5.3 with built-in Kotlin, Kotlin and Compose compiler 2.4.21, JDK 17 and the stable Android 17 SDK. Compile against API 37.1 for Compose 1.13.1, target API 37 and support API 29 and newer. The Android namespace and application ID are both `works.dreamteam.xiascreen`. Use the current stable Compose BOM, Material 3, Activity Compose, Lifecycle and Preferences DataStore.
2. **Integrate the companion endpoint.** The desktop worker exposes a separate loopback listener with read-only `GET /status` and maps the fixed phone port `tcp:18765` through ADB reverse. The endpoint identifies XiaScreen and reports an opaque session identifier, the current connection phase, observed transport, dimensions, codecs, cumulative media counters and viewer count. Scope reverse mappings to the current session, including cleanup and conflict handling. Keep the viewer and its control routes separate. The phone client makes the fixed request directly to `http://127.0.0.1:18765/status`, without proxy or redirects. It bounds request time and response size, validates the typed response, and permits cleartext for that loopback address only.
3. **Model connection and preferences.** Expose an immutable screen state through a ViewModel and collect it with lifecycle-aware Compose APIs. Start polling immediately in the foreground at approximately one-second intervals, cancel queued and in-flight work on stop, and prompt a fresh read on retry. Distinguish unavailable, idle, connecting, streaming, reconnecting and invalid response. Use received video counter deltas and elapsed monotonic time for incoming FPS. Clear its history on a different session, lost or paused connection, a counter reset or an invalid sampling interval. Compute history from real timestamped reads and limit it to the most recent 12 seconds. Keep the selected setup method and theme in Preferences DataStore.
4. **Build the reviewed Compose UI.** Use a single activity and lifecycle-aware state collection. Provide the setup guides, connection check and recovery, live summary, diagnostics sheet and preferences. Keep user-selected setup instructions independent of observed transport. Reuse a locally owned set of Compose components and theme tokens. Support system Back, light and dark themes, TalkBack, RTL, large font sizes, narrow and landscape layouts, and edge-to-edge insets. Limit state saved across recreation to user-facing navigation and choices.
5. **Apply the relevant Modern Android Development guidance.** Follow Google's official skills for Compose layouts, accessibility, threading and recomposition, AndroidX/Compose testing, Gradle and built-in Kotlin. Select skills based on concrete needs of this app. See the [project skill record](../design/android/jetpack-skills.md).

## Verification

| Layer | Check |
| --- | --- |
| JVM | Validate endpoint identity and schema, status/transport mapping, missing and invalid payloads, timeout and disconnect transitions, session replacement, counter resets, invalid sample intervals, retry, lifecycle cancellation and settings updates. |
| Android build | Run `./gradlew :app:assembleDebug :app:lintDebug :app:testDebugUnitTest :app:assembleDebugAndroidTest` on JDK 17. Add the same checks to Android CI. |
| Emulator | Run Compose instrumentation and exercise the actual desktop status bridge. Verify setup, a failed check, reconnection, live counters, disabled audio, the diagnostics and settings Back path, theme persistence, rotation, large text and a narrow phone layout. Capture representative light and dark screens without device or network identifiers. |
| Desktop regression | Build and run native tests, confirm normal viewer operation and verify the isolated endpoint on supported desktop hosts where available. An emulator can establish end-to-end integration. Physical USB and Wi-Fi remain separate measurements. |
