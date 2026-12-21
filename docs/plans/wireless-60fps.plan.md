# Wireless mirroring at 60 fps

## Goal and review

Connect the attached Infinix X6853 physical display to XiaScreen's native Linux viewer over the local Wi-Fi network. Measure delivery during sustained motion and fix any demonstrated source, transport, decode or presentation bottleneck. Keep existing work in progress and the scrcpy submodule intact. Review this plan before implementing product changes.

## Baseline and transport proof

1. Identify the already authorized phone via ADB. Check the phone's Wi-Fi association, IPv4 route, refresh rate and thermal state. Rejoin the PC's existing saved network if necessary. Keep passwords and device identifiers out of reports.
2. Check the release viewer with `--doctor`. Start with gaming settings and Opus, compare software and hardware decode if available. Keep the HTTP server on loopback.
3. Exercise `--viewer native --wireless` using the existing USB bootstrap. Verify that the active serial is the same phone on the LAN and that the socket carries media traffic. Exclude USB from the measured path. Check that video and audio counters advance and that reconnects do not strand the viewer. Clean up temporary test tools and mappings.
4. Use continuous, repeatable motion on the physical screen. Record actual encoded dimensions and refresh rate. Distinguish idle frame suppression from dropped frames. Compare a USB control with the same scene as needed. A tall panel scaled to a 1920-pixel long edge is below 1080p. Also test the full panel when possible and report any resolution tradeoff.

## Measure and stabilize

1. Sample bridge ingress, native decoded and displayed rates, mailbox skips, decode time and session continuity. Measure intervals and tail behavior where available. Exclude startup from throughput measurements and report reconnects independently.
2. If ingress is low, check source cadence and Wi-Fi timing before changing bitrate, encoder settings or capture limits. If decode falls behind, check the decode backend and CPU load. If decoded frames arrive in bursts, test bounded presentation buffering with a latency limit. Keep the reference chain intact and avoid stale frames on resets.
3. Prefer working settings when sufficient. After review, make only evidence-backed changes, add regression tests for each fix and document the verified launch options and limitations. Keep USB, audio, control, browser and OBS paths working.

## Verification

Compare short tuning runs under identical conditions. For the sustained check, use the project's 15-minute moving-content benchmark as a reference, targeting at least 59.5 fps at the low first percentile, fewer than 0.1% dropped frames and no disconnects. Identify the sampling interval, report average and low rates separately and distinguish app-level presentation from physical display timing. Do not infer a sustained pass from the configured cap or a brief peak.

For code changes, build and test Linux release and debug with sanitizers, run relevant concurrency tests and check Windows where a host is available. Report unsupported platforms and any unmeasured criteria explicitly. Leave a working wireless viewer available for use if the phone remains connected, with instructions to stop wireless ADB.
