# Automatic USB and Wi-Fi selection on the PC

## User experience

Run the existing desktop binary with no arguments. Start mirroring when ADB reports an authorized USB or wireless connection, wait if neither is ready, and prefer USB if both are ready. Change sessions when the available connection changes. Let explicit wireless preference, preset and individual settings take precedence. Do not enable wireless debugging or search the LAN on an ordinary launch.

## Implementation

1. Use the same ADB serial classification for tracker selection, handoff, disconnect handling, native pacing and companion status. Include paired wireless debugging service names as well as IP and port addresses. Ignore unusable entries and keep the current session when only the order of equally preferred devices changes.
2. Resolve the default stream settings at each session start. Use the existing gaming settings over USB and wireless settings over Wi-Fi. Keep CLI overrides across reconnects. Preserve the existing explicit USB to wireless setup path. Keep the status reverse mapping, media reset and phone disconnect behavior scoped to the selected session.
3. Show the chosen transport and preset in the PC diagnostics. Update the command help and quickstart to explain authorization, USB priority, wireless fallback and the first connection.
4. Cover selection, reordered snapshots, disconnect suppression, named wireless endpoints and session options in GoogleTest. Exercise transitions through the actual executable, including waiting, switching in both directions and an explicit preference. Build Linux release and sanitizer debug targets, run CTest, and check Windows and hardware where available.

## Linux verification

- Both `cmake --build --preset linux-release` and `cmake --build --preset linux-debug` succeeded. All 69 CTest cases passed per preset, including the ASan and UBSan debug build.
- A temporary Android emulator ran the companion and scrcpy server. A controlled ADB tracker supplied USB, TCP and wireless debugging service names for the same emulator. The PC selected USB, switched to the two wireless endpoints, retained the active endpoint on reorder and returned to USB. The companion displayed Wi-Fi and its Disconnect button kept the session stopped until both routes detached.
- The emulator initially reduced H.265 to 288 × 512 after an encoder error. Automatic native Wi-Fi mode now retries H.264 before allowing downsizing. The repeat held 1080 × 1920 on each route. An isolated ADB server exited once during a rapid reverse mapping change. After reconnecting the emulator, the repeat completed without another exit.
- A synthetic loopback source supplied 1920 × 1080 at 60 fps with Opus. Over roughly nine seconds per preset the offscreen software viewer averaged 59.99 displayed fps on H.264 gaming and 60.05 on H.265 wireless, with no skips reported in the samples. The OBS probe received 480 frames over eight seconds on each route. Physical USB, Wi-Fi radio behavior, sustained 60 fps and Windows remain unverified.
