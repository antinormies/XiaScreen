# Android connection checks and streaming quality

## Proposed behavior for review

**Check connection** verifies the method selected on the setup screen. Opening the companion during a live stream still shows the real connection automatically. Add a **Video quality** row to the streaming screen. It opens a single-choice sheet with Auto and the supported resolution targets. Apply a choice to the stream on the PC and confirm the resulting dimensions on the phone.

| Choice | Short edge of the captured picture | USB | Wi-Fi |
| --- | --- | --- | --- |
| Auto | Current PC defaults and flags | Yes | Yes |
| HD | 720 pixels | When supported | When supported |
| Full HD | 1080 pixels | When supported | When supported |
| QHD (2K) | 1440 pixels | When supported | Initially disabled |
| 4K UHD | 2160 pixels | When supported | Initially disabled |

The higher wireless limits are a proposed product decision. USB alone cannot establish support for a resolution. Use the common consumer label 2K for 1440p QHD and put the pixel count beside it. Preserve the capture aspect ratio and never upscale. The connected phone reports 1080 × 2436. Its physical screen can supply up to FHD by this definition. For 720p on this phone the nominal target is 720 × 1624. Encoder alignment can affect the final dimensions.

## 1. Make checking specific to the requested method

- `XiaScreenApp.requestCheck()` currently sends an unqualified Retry. `ConnectionMonitor` records the actual transport, but any live session opens the streaming screen. Pass the requested transport with an explicit check or retry, including checks from troubleshooting. Capture it before asynchronous preference writes and retain it across rotation. Keep the saved setup method distinct from the observed connection.
- USB setup should cover the PC viewer, a data cable, an unlocked phone, USB debugging and approval of the PC. Wi-Fi setup should cover a shared trusted network, pairing and connecting with wireless debugging on supported devices, and the existing USB bootstrap via Alt+W or Switch to Wi-Fi. Explain that when USB is preferred the user should wait for wireless readiness before unplugging. See the [Android ADB setup guide](https://developer.android.com/tools/adb).
- Use the existing loopback `GET /status` over ADB reverse for both routes. The PC knows which connection is carrying video. A plugged cable, charging state or Wi-Fi association cannot prove the stream's route. Do not scan the LAN, read the network name, change debugging settings or require extra Android permissions.
- For a manual check, validate app identity, transport, session and frame evidence. An idle or empty transport stays pending. A matching transport with no frames shows Waiting for video. A verified stream on the other method shows a specific message such as “Streaming over USB. Waiting for Wi-Fi.” Offer the relevant next step and an action to view the existing stream. Continue checking until success, cancellation or an actionable retry state. Preserve the working session.
- Reset the pending check on cancellation, a new selection or success. Keep foreground polling cancellable and ignore stale responses. After a successful check, show automatic PC handoffs normally. Keep Disconnect and its suppression rules intact.

## 2. Determine which quality choices are meaningful

- In the PC bridge, derive nominal capture dimensions from the active display via a bounded, cached ADB display query covering the effective display size and overrides. Use the configured virtual display dimensions when relevant. Avoid inferring the native resolution from a downscaled frame. Invalidate on device or display change. Keep subprocess work off the frame handling path.
- Calculate each target from the short edge. Convert it to scrcpy's long-edge `max_size` with aspect ratio and encoder alignment accounted for. Keep the current codec, frame rate and audio settings. Respect explicit PC size ceilings and display why an option is unavailable. Auto restores the launch configuration. Treat unknown source bounds conservatively.
- Intersect PC transport and source limits with the phone's supported capture codec, size and frame rate using [Android video capabilities](https://developer.android.com/reference/android/media/MediaCodecInfo.VideoCapabilities). Probe outside Compose rendering and cache by codec and display. Device capability reports are estimates. Validate by observing real frames after the change. Show the received pixel dimensions separately from the selected setting.
- Limit a manual selection to the active phone and method. Re-evaluate it when the connection changes. Start a different phone or method in Auto. Keep a selected value on recovery of the same connection. Never carry an unsupported choice across a switch.

## 3. Apply the chosen resolution on the PC

- Extend the isolated companion `GET /status` response with optional quality data for supported choices, selected value, pending change and failure state. Keep existing fields compatible. New Android builds retain read-only stream details with older PC builds and explain how to enable the picker. Old Android builds can continue reading status.
- Add an empty-body `POST /quality` on the same loopback-only listener as Disconnect. Require one current `X-XiaScreen-Session` header and a single enumerated quality value. Reuse the existing HTTP limits and origin checks. Reject duplicate or invalid input, stale sessions, concurrent changes and unsupported choices without affecting the live stream. Keep controls off the public viewer routes.
- Acknowledge an accepted request before changing the media session. Recheck the active session and method before applying it. Reuse the PC viewer and owned status mapping. Restart the scrcpy stream only when necessary, with a fresh session ID, and clear decoder caches and FPS history. The upstream resize control targets virtual displays. Do not change the phone's system resolution or patch the submodule.
- Treat the first verified frames at the requested size as success. If the stream cannot start, produces a materially smaller resolution or times out, restore the prior working settings once and report the outcome. Prevent stale callbacks or a late rollback from interrupting a handoff, disconnect or different phone.

## 4. Android UI and verification

- Extend the typed status parser, loopback client, ViewModel and Compose state. Put Video quality beside the existing stream details. Show selected, unavailable and applying states with accessible labels. Avoid duplicate submissions and preserve Back navigation and focus. Wait for confirmed status after a change. Keep errors actionable and keep Disconnect available after an error.
- The project already uses constructor injection, JUnit 4, coroutine test fakes and AndroidX Compose tests. Add deterministic coverage for matching and mismatched transport, no video, stale polls, reconnects, quality capabilities, old bridge compatibility, pending requests, rollback and disconnect. Verify TalkBack semantics, rotation, small screens, large text and light and dark themes.
- Add C++ GoogleTests for tall and landscape displays, alignment, source limits, USB and wireless rules, CLI overrides, valid and invalid HTTP requests, handoff races and recovery. Build Linux release and ASan/UBSan debug and run CTest. Run the Windows release build and tests where available.
- Run `./gradlew :app:assembleDebug :app:lintDebug :app:testDebugUnitTest :app:assembleDebugAndroidTest` and the connected Android suite on an isolated emulator. Verify the real PC and Android combination for Auto → HD → FHD → Auto, transport mismatches and a failed change. Exercise higher tiers with suitable sources. Check 1080p60 playback, audio, diagnostics and disconnect. Document which checks use simulated connections and which use physical hardware.
- Update the quickstart and report both build paths. Both components need the change to apply video quality.
