#pragma once

#include "native/ffmpeg_decoders.hpp"
#include "native/video_config_merger.hpp"
#include "studio/studio_audio_mixer.hpp"
#include "studio/studio_broadcast.hpp"
#include "studio/studio_compositor.hpp"
#include "studio/studio_protocol.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace works::dreamteam::xiascreen::studio {

struct StudioProgramConfig {
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int preview_width = 640;
    int preview_height = 360;
    int preview_fps = 20;
    // Preview stays disabled until a renderer explicitly attaches or configures preview
    // so early frames emitted before UI listeners subscribe cannot exhaust the ACK window.
    bool preview_enabled = false;
    // Program preview frames are optional; Studio displays its local GPU preview and keeps
    // preview_enabled for the separate phone preview stream.
    bool program_preview_enabled = true;
    bool monitor_audio_enabled = false;
    int video_bitrate_kbps = 6000;
    // Bounded privacy cutoff when phone video input stops silently without explicit disconnect.
    int phone_stale_timeout_ms = 2500;
};

struct StudioEngineOptions {
    CompositorMode compositor_mode = CompositorMode::Auto;
    native::HwDecPreference hwdec_pref = native::HwDecPreference::Auto;
};

// Complete native C++20 studio engine coordinating phone decode, multi-layer GPU/CPU compositing,
// independent 48 kHz audio mixing, preview flow-control, and native H.264/AAC RTMPS broadcasting.
class StudioEngine {
public:
    using EmitFrameCallback = std::function<void(std::vector<std::byte> encoded_frame)>;

    StudioEngine(StudioEngineOptions opts, EmitFrameCallback emit_cb);
    ~StudioEngine();

    StudioEngine(const StudioEngine&) = delete;
    StudioEngine& operator=(const StudioEngine&) = delete;

    // Initializes SDL3 GPU compositor on the calling (main) thread before starting stdin IPC.
    void init_compositor_on_current_thread();

    // Runs SDL3 GPU init (if not already done), 60 Hz compositing, and SDL3 teardown strictly on the
    // caller's thread (the main thread in xiascreen-studio), while audio runs on a dedicated worker thread.
    // Returns promptly after request_stop() or shutdown command.
    void run_on_current_thread();

    // Background-thread mode (used by unit tests that drive input from the test thread).
    void start();

    // Thread-safe non-blocking stop signal (wakes run_on_current_thread() or background loops promptly).
    void request_stop();

    // Signals stop, stops broadcast, joins background threads, and releases decoders.
    void stop();

    // Probes capabilities on the calling thread (used by --probe on main()).
    [[nodiscard]] std::string probe_capabilities_on_current_thread();

    // Processes one decoded StudioFrame arriving from stdin / test harness.
    void handle_input_frame(const StudioFrame& frame);

    [[nodiscard]] bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool stop_requested() const noexcept { return stop_requested_.load(std::memory_order_acquire); }
    [[nodiscard]] BroadcastStats broadcast_stats() const { return broadcaster_.stats(); }
    [[nodiscard]] std::string active_compositor_backend() const { return compositor_.active_backend(); }
    [[nodiscard]] std::string build_capabilities_json() const;
    [[nodiscard]] std::string build_stats_json() const;

private:
    void handle_control_json(std::string_view json);
    void handle_phone_ws_envelope(std::span<const std::byte> envelope);
    void handle_overlay_rgba(std::uint32_t seq, std::span<const std::byte> payload);
    void handle_external_pcm(std::span<const std::byte> payload);
    void apply_scene_json(std::string_view json);
    void apply_mixer_json(std::string_view json);

    void check_phone_stale_privacy(std::int64_t now_us, int stale_timeout_ms);
    void clear_phone_preview_frame_locked();
    void video_loop_body();
    void audio_loop();
    void emit_json(std::string_view json);

    // Converts the latest decoded phone frame to a bounded phone-only RGBA preview.
    // Declared here and defined in the .cpp so headers avoid libswscale includes.
    struct PhonePreviewConverter;
    std::unique_ptr<PhonePreviewConverter> phone_preview_converter_;

    StudioEngineOptions opts_;
    EmitFrameCallback emit_cb_;

    StudioCompositor compositor_;
    StudioAudioMixer mixer_;
    StudioBroadcaster broadcaster_;
    StudioCapabilities capabilities_;

    // Phone decode state (guarded by phone_mutex_).
    std::mutex phone_mutex_;
    native::NativeVideoDecoder phone_video_dec_;
    native::NativeAudioDecoder phone_audio_dec_;
    native::VideoConfigMerger phone_video_merger_;
    protocol::CodecId phone_video_codec_ = protocol::CodecId::Disabled;
    protocol::CodecId phone_audio_codec_ = protocol::CodecId::Disabled;
    std::uint32_t phone_width_ = 0;
    std::uint32_t phone_height_ = 0;
    std::atomic<bool> phone_online_{false};
    std::atomic<std::int64_t> last_phone_video_steady_us_{0};
    std::atomic<bool> stale_keyframe_requested_{false};
    std::atomic<std::uint64_t> phone_frames_decoded_{0};
    // Latest decoded phone frame for the separate Phone Preview view only. Never
    // passed to the Camera + Avatar program compositor by Studio runtime.
    std::shared_ptr<const AVFrame> phone_preview_frame_;
    std::uint64_t phone_preview_frame_gen_{0};
    std::string phone_state_str_{"idle"};
    std::string phone_transport_str_;

    mutable std::mutex config_mutex_;
    StudioProgramConfig program_cfg_{};

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<std::uint32_t> out_seq_{1};
    std::atomic<std::uint32_t> preview_sent_seq_{0};
    std::atomic<std::uint32_t> preview_acked_seq_{0};
    std::atomic<std::uint32_t> phone_preview_sent_seq_{0};
    std::atomic<std::uint32_t> phone_preview_acked_seq_{0};
    std::atomic<std::uint64_t> program_frames_composed_{0};
    std::atomic<double> measured_program_fps_{0.0};
    std::atomic<double> measured_phone_fps_{0.0};

    // Shared monotonic broadcast origin clock (microseconds).
    std::atomic<bool> broadcast_clock_active_{false};
    std::atomic<std::int64_t> broadcast_start_steady_us_{0};
    std::atomic<std::uint64_t> broadcast_audio_samples_{0};

    std::thread video_thread_;
    std::thread audio_thread_;
};

} // namespace works::dreamteam::xiascreen::studio
