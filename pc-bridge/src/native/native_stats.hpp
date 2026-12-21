#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace works::dreamteam::xiascreen::native {

enum class AudioOutputState : std::uint8_t {
    Waiting = 0,
    Disabled,
    Playing,
    Quiet,
    Muted,
    Unavailable,
};

[[nodiscard]] inline constexpr std::string_view to_string(AudioOutputState state) noexcept {
    switch (state) {
        case AudioOutputState::Waiting:
            return "Waiting";
        case AudioOutputState::Disabled:
            return "Disabled";
        case AudioOutputState::Playing:
            return "Playing";
        case AudioOutputState::Quiet:
            return "Quiet";
        case AudioOutputState::Muted:
            return "Muted";
        case AudioOutputState::Unavailable:
            return "Unavailable";
    }
    return "Waiting";
}

struct NativeStatsSnapshot {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    double ingress_fps = 0.0;
    double decoded_fps = 0.0;
    double displayed_fps = 0.0;
    double skipped_fps = 0.0;
    double incoming_mbps = 0.0;
    double avg_decode_ms = 0.0;
    std::uint32_t video_queue_depth = 0;
    std::uint32_t audio_buffered_ms = 0;
    bool has_ingress_rate = false;
    bool has_display_rate = false;
    std::string state{"idle"};
    std::string device_name;
    std::string transport;
    std::string video_codec;
    std::string decoder_backend{"pending"};
    std::string renderer_name;
    AudioOutputState audio_state = AudioOutputState::Waiting;
};

// Monotonic, thread-safe real-time telemetry tracker for the native PC viewer HUD.
class NativeStatsTracker {
public:
    using Clock = std::chrono::steady_clock;

    explicit NativeStatsTracker(Clock::time_point initial_time = Clock::now())
        : last_sample_time_(initial_time) {}

    void reset_stream(Clock::time_point now = Clock::now()) {
        ingress_frames_.store(0, std::memory_order_relaxed);
        ingress_bytes_.store(0, std::memory_order_relaxed);
        decoded_frames_.store(0, std::memory_order_relaxed);
        decode_time_us_.store(0, std::memory_order_relaxed);
        displayed_frames_.store(0, std::memory_order_relaxed);
        skipped_frames_.store(0, std::memory_order_relaxed);
        video_queue_depth_.store(0, std::memory_order_relaxed);
        audio_buffered_ms_.store(0, std::memory_order_relaxed);
        width_.store(0, std::memory_order_relaxed);
        height_.store(0, std::memory_order_relaxed);
        received_any_video_.store(false, std::memory_order_relaxed);
        displayed_any_frame_.store(false, std::memory_order_relaxed);
        audio_state_.store(AudioOutputState::Waiting, std::memory_order_relaxed);

        std::lock_guard<std::mutex> lock(meta_mutex_);
        last_sample_time_ = now;
        video_codec_.clear();
        decoder_backend_ = "pending";
    }

    void record_ingress_video(std::size_t payload_bytes) noexcept {
        received_any_video_.store(true, std::memory_order_relaxed);
        ingress_frames_.fetch_add(1, std::memory_order_relaxed);
        ingress_bytes_.fetch_add(payload_bytes, std::memory_order_relaxed);
    }

    void record_decoded_frame(std::uint64_t decode_duration_us) noexcept {
        decoded_frames_.fetch_add(1, std::memory_order_relaxed);
        decode_time_us_.fetch_add(decode_duration_us, std::memory_order_relaxed);
    }

    void record_displayed_frame(std::uint32_t width, std::uint32_t height) noexcept {
        displayed_any_frame_.store(true, std::memory_order_relaxed);
        width_.store(width, std::memory_order_relaxed);
        height_.store(height, std::memory_order_relaxed);
        displayed_frames_.fetch_add(1, std::memory_order_relaxed);
    }

    void record_skipped_frame() noexcept {
        skipped_frames_.fetch_add(1, std::memory_order_relaxed);
    }

    void set_video_queue_depth(std::uint32_t depth) noexcept {
        video_queue_depth_.store(depth, std::memory_order_relaxed);
    }

    void set_audio_buffered_ms(std::uint32_t ms) noexcept {
        audio_buffered_ms_.store(ms, std::memory_order_relaxed);
    }

    void set_audio_state(AudioOutputState state) noexcept {
        audio_state_.store(state, std::memory_order_relaxed);
    }

    void set_session_meta(std::string_view state, std::string_view device_name, std::string_view transport) {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        state_.assign(state);
        if (!device_name.empty() || state == "idle" || state == "reconnecting") {
            device_name_.assign(device_name);
        }
        transport_.assign(transport);
    }

    void set_video_codec(std::string_view codec) {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        video_codec_.assign(codec);
    }

    void set_decoder_backend(std::string_view backend) {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        decoder_backend_.assign(backend);
    }

    void set_renderer_name(std::string_view renderer) {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        renderer_name_.assign(renderer);
    }

    [[nodiscard]] NativeStatsSnapshot sample(Clock::time_point now = Clock::now()) {
        const std::uint64_t in_frames = ingress_frames_.exchange(0, std::memory_order_relaxed);
        const std::uint64_t in_bytes = ingress_bytes_.exchange(0, std::memory_order_relaxed);
        const std::uint64_t dec_frames = decoded_frames_.exchange(0, std::memory_order_relaxed);
        const std::uint64_t dec_us = decode_time_us_.exchange(0, std::memory_order_relaxed);
        const std::uint64_t disp_frames = displayed_frames_.exchange(0, std::memory_order_relaxed);
        const std::uint64_t skip_frames = skipped_frames_.exchange(0, std::memory_order_relaxed);

        NativeStatsSnapshot snap;
        snap.width = width_.load(std::memory_order_relaxed);
        snap.height = height_.load(std::memory_order_relaxed);
        snap.video_queue_depth = video_queue_depth_.load(std::memory_order_relaxed);
        snap.audio_buffered_ms = audio_buffered_ms_.load(std::memory_order_relaxed);
        snap.audio_state = audio_state_.load(std::memory_order_relaxed);

        double elapsed_ms = 0.0;
        {
            std::lock_guard<std::mutex> lock(meta_mutex_);
            elapsed_ms = std::chrono::duration<double, std::milli>(now - last_sample_time_).count();
            last_sample_time_ = now;
            snap.state = state_;
            snap.device_name = device_name_;
            snap.transport = transport_;
            snap.video_codec = video_codec_;
            snap.decoder_backend = decoder_backend_;
            snap.renderer_name = renderer_name_;
        }

        const bool valid_interval = elapsed_ms > 0.0 && elapsed_ms <= 4000.0;
        if (valid_interval) {
            const double sec = elapsed_ms / 1000.0;
            if (received_any_video_.load(std::memory_order_relaxed)) {
                snap.has_ingress_rate = true;
                snap.ingress_fps = static_cast<double>(in_frames) / sec;
                snap.decoded_fps = static_cast<double>(dec_frames) / sec;
                snap.incoming_mbps = (static_cast<double>(in_bytes) * 8.0) / (elapsed_ms * 1000.0);
            }
            if (displayed_any_frame_.load(std::memory_order_relaxed)) {
                snap.has_display_rate = true;
                snap.displayed_fps = static_cast<double>(disp_frames) / sec;
                snap.skipped_fps = static_cast<double>(skip_frames) / sec;
            }
            if (dec_frames > 0U) {
                snap.avg_decode_ms = (static_cast<double>(dec_us) / static_cast<double>(dec_frames)) / 1000.0;
            }
        }

        return snap;
    }

private:
    std::atomic<std::uint64_t> ingress_frames_{0};
    std::atomic<std::uint64_t> ingress_bytes_{0};
    std::atomic<std::uint64_t> decoded_frames_{0};
    std::atomic<std::uint64_t> decode_time_us_{0};
    std::atomic<std::uint64_t> displayed_frames_{0};
    std::atomic<std::uint64_t> skipped_frames_{0};
    std::atomic<std::uint32_t> video_queue_depth_{0};
    std::atomic<std::uint32_t> audio_buffered_ms_{0};
    std::atomic<std::uint32_t> width_{0};
    std::atomic<std::uint32_t> height_{0};
    std::atomic<bool> received_any_video_{false};
    std::atomic<bool> displayed_any_frame_{false};
    std::atomic<AudioOutputState> audio_state_{AudioOutputState::Waiting};

    std::mutex meta_mutex_;
    Clock::time_point last_sample_time_;
    std::string state_{"idle"};
    std::string device_name_;
    std::string transport_;
    std::string video_codec_;
    std::string decoder_backend_{"pending"};
    std::string renderer_name_;
};

} // namespace works::dreamteam::xiascreen::native
