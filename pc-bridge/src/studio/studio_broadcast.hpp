#pragma once

#include "native/ffmpeg_decoders.hpp"
#include "studio/studio_protocol.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace works::dreamteam::xiascreen::studio {

struct StudioCapabilities {
    std::string preferred_video_encoder;
    std::vector<std::string> video_encoders;
    std::string audio_encoder;
    bool rtmps_supported = false;
    bool rtmp_supported = false;
    bool flv_muxer_supported = false;
    bool hw_decode_available = false;
    std::string hw_decode_backend;
    bool broadcast_ready = false;
};

[[nodiscard]] StudioCapabilities probe_studio_capabilities();

// Installs a thread-safe FFmpeg av_log callback that redacts rtmp/rtmps URLs and active stream keys.
void install_redacted_ffmpeg_log_callback();

// Optional observer hook (used by unit tests) invoked with each already-redacted FFmpeg log line.
void set_ffmpeg_log_observer_for_test(std::function<void(std::string_view)> observer);

enum class BroadcastState : std::uint8_t {
    Idle = 0,
    Connecting,
    Live,
    Stopping,
    Error,
};

[[nodiscard]] std::string_view to_string(BroadcastState state) noexcept;

struct BroadcastConfig {
    std::string base_url;
    std::string stream_key;
    bool allow_loopback_rtmp = false;
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int video_bitrate_kbps = 6000;
    int audio_bitrate_kbps = 160;
    int keyframe_interval_sec = 2;
    int io_timeout_ms = 5000;
    // Optional explicit output format override for isolated local tests (default "flv").
    std::string muxer_format{"flv"};
    // Optional CA bundle file path for TLS verification (default empty uses OS/OpenSSL default store).
    std::string ca_file;
};

struct BroadcastStats {
    BroadcastState state = BroadcastState::Idle;
    std::string video_encoder;
    std::string audio_encoder;
    std::uint64_t video_frames_sent = 0;
    std::uint64_t video_frames_dropped = 0;
    std::uint64_t audio_frames_sent = 0;
    std::uint64_t bytes_sent = 0;
    double bitrate_kbps = 0.0;
    double duration_sec = 0.0;
    std::string last_error;
};

// Native C++20 libavcodec (HW-first H.264 -> libx264 fallback + 48 kHz AAC) + libavformat FLV/RTMPS streamer.
// Secrets live strictly in memory during avio_open2 and are wiped immediately via OPENSSL_cleanse.
class StudioBroadcaster {
public:
    static constexpr std::size_t kMaxPendingVideoFrames = 3U;
    static constexpr std::size_t kMaxPendingAudioFrames = 16U;

    using StateCallback = std::function<void(BroadcastState, std::string_view message)>;

    explicit StudioBroadcaster(StateCallback on_state = {});
    ~StudioBroadcaster();

    StudioBroadcaster(const StudioBroadcaster&) = delete;
    StudioBroadcaster& operator=(const StudioBroadcaster&) = delete;

    // Validates URL/key, spawns bounded broadcast worker thread, and wipes secrets from `cfg` immediately.
    [[nodiscard]] bool start(BroadcastConfig cfg, std::string& error_out);

    // Interrupts any blocked network I/O via AVIOInterruptCB and joins worker promptly.
    void stop();

    // Non-blocking enqueue from compositor thread (drops on overflow and forces next IDR keyframe).
    void push_video_yuv420p(native::AvFramePtr frame, std::int64_t pts_us);

    // Non-blocking enqueue from independent 48 kHz audio mixer thread (interleaved stereo float32, 1024 frames).
    void push_audio_pcm_48k_stereo(std::span<const float> interleaved, std::int64_t pts_us);

    [[nodiscard]] BroadcastStats stats() const;
    [[nodiscard]] bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool is_live() const noexcept { return live_.load(std::memory_order_acquire); }

private:
    struct PendingVideo {
        native::AvFramePtr frame;
        std::int64_t pts_us = 0;
        std::chrono::steady_clock::time_point enqueued_at;
    };

    struct PendingAudio {
        std::vector<float> interleaved;
        std::int64_t pts_us = 0;
    };

    struct AvFormatContextDeleter {
        void operator()(AVFormatContext* ctx) const noexcept {
            if (ctx) {
                if (ctx->pb) {
                    avio_closep(&ctx->pb);
                }
                avformat_free_context(ctx);
            }
        }
    };
    using AvFormatContextPtr = std::unique_ptr<AVFormatContext, AvFormatContextDeleter>;

    static int avio_interrupt_cb(void* opaque) noexcept;
    void worker_loop(BroadcastConfig cfg, ValidatedDestination dest);
    [[nodiscard]] bool open_video_encoder(
        const BroadcastConfig& cfg,
        native::AvCodecContextPtr& ctx_out,
        native::AvBufferRefPtr& hw_dev_out,
        std::string& encoder_name_out,
        std::string& error_out);
    [[nodiscard]] bool open_audio_encoder(
        const BroadcastConfig& cfg,
        native::AvCodecContextPtr& ctx_out,
        std::string& error_out);
    [[nodiscard]] bool encode_and_write_video(
        AVFormatContext* fmt_ctx,
        AVStream* stream,
        AVCodecContext* enc,
        AVFrame* yuv_frame,
        std::int64_t pts_us,
        bool force_keyframe,
        AVPacket* pkt,
        native::AvFramePtr& vaapi_nv12_staging,
        std::int64_t& last_dts,
        std::string& error_out);
    [[nodiscard]] bool encode_and_write_audio(
        AVFormatContext* fmt_ctx,
        AVStream* stream,
        AVCodecContext* enc,
        std::span<const float> interleaved,
        std::int64_t pts_us,
        AVPacket* pkt,
        native::AvFramePtr& aac_frame_staging,
        std::int64_t& last_dts,
        std::string& error_out);
    void set_state(BroadcastState state, std::string_view message);

    StateCallback on_state_;
    std::atomic<bool> running_{false};
    std::atomic<bool> live_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<std::int64_t> io_deadline_ms_{0};

    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<PendingVideo> video_q_;
    std::deque<PendingAudio> audio_q_;
    bool force_keyframe_ = true;

    mutable std::mutex stats_mutex_;
    BroadcastStats stats_{};
    std::chrono::steady_clock::time_point live_since_{};

    std::thread worker_;
};

} // namespace works::dreamteam::xiascreen::studio
