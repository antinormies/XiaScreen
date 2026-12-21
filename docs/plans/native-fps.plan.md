# Native capture and frame rate

The approved [connection and quality plan](connection-quality.plan.md) now includes a separate Native choice and frame rate control.

1. Query effective full display size using ADB, honoring overrides and virtual displays. Native requests the source without scaling. Keep Native separate from Auto and FHD even where their dimensions coincide. Expose source dimensions and actual received dimensions, allowing for alignment and rotation.
2. Combine the active display's supported refresh rates, standard frame limits up to its maximum, explicit PC limits and phone encoder capabilities at the selected dimensions. Offer Auto, 24, 30, 60, 90, 120 and additional supported display rates where applicable. Keep requested ceilings distinct from measured FPS. Do not change the phone refresh rate.
3. Submit the quality and frame rate together via the isolated status API, preserving the unchanged selection. Keep explicit PC bounds and the approved high-resolution transport policy. Reject stale and unsupported requests, confirm a new stream by its frames and restore previous settings on failure.
4. Cover tall and rotated displays, low and high refresh panels, encoder restrictions, CLI ceilings, capability changes, independent edits, cancellation and recovery. Verify with Linux release and sanitizer builds, Android JVM tests, lint, Compose instrumentation and live checks on available devices. Document observed performance separately from supported settings.
