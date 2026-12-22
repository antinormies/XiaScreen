#pragma once

#include "native/ffmpeg_decoders.hpp"
#include "native/native_media_sink.hpp"
#include "native/native_stats.hpp"
#include "native/video_config_merger.hpp"
#include "native/viewport_math.hpp"
#include "native/wifi_frame_pacer.hpp"
#include "xiascreen/protocol/control_codec.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

struct SDL_AudioStream;
struct SDL_Renderer;
struct SDL_Texture;
struct SDL_Window;

namespace works::dreamteam::xiascreen::native {

struct NativeViewerConfig {
    HwDecPreference hwdec = HwDecPreference::Auto;
    int vsync = 0; // 0 = immediate/lowest latency, 1 = vsync, -1 = adaptive
    bool show_hud = true;
    std::uint32_t wifi_buffer_ms = 60U; // Wi-Fi-only bounded PTS smoothing (0 disables; USB is always 0)
    std::string title{"XiaScreen Native"};
};

struct NativeControlCallbacks {
    std::function<void(const protocol::TouchEvent&)> on_touch{};
    std::function<void(const protocol::ScrollEvent&)> on_scroll{};
    std::function<void()> on_back{};
    std::function<void(std::int32_t keycode)> on_keycode{};
    std::function<void()> on_rotate{};
    std::function<void(bool power_on)> on_display_power{};
    std::function<void()> on_switch_wifi{};
    std::function<void()> on_request_reset_video{};
    std::function<void(bool approve)> on_pairing_decision{};
    std::function<void(std::string_view)> on_listener_action{};
};

// Native C++20 SDL3 + FFmpeg PC viewer.
// Receives demuxed scrcpy packets directly in-process (zero WebSocket/browser hops),
// decodes video/audio on dedicated std::jthread workers, and presents via SDL3 GPU
// shaders on the main thread with a dedicated toggleable right-hand control/stats sidebar (F3).
class SdlNativeViewer final : public NativeMediaSink {
public:
    SdlNativeViewer(NativeViewerConfig config, NativeControlCallbacks callbacks);
    ~SdlNativeViewer() override;

    SdlNativeViewer(const SdlNativeViewer&) = delete;
    SdlNativeViewer& operator=(const SdlNativeViewer&) = delete;

    // Must be called on the main thread. Blocks until the window closes or request_quit() is called.
    // Returns false if SDL video initialization fails (caller can fall back to browser mode).
    [[nodiscard]] bool run(std::string& error_out);

    // Safe to call from any thread (e.g. SIGINT/SIGTERM handler).
    void request_quit() noexcept;

    [[nodiscard]] NativeStatsSnapshot latest_stats() const;

    // NativeMediaSink overrides (called from Asio I/O thread).
    void on_session_status(
        std::string_view state,
        std::string_view device_name,
        std::string_view transport,
        std::string_view message) override;

    void on_video_format(
        protocol::CodecId codec,
        std::uint32_t width,
        std::uint32_t height) override;

    void on_video_packet(
        const protocol::MediaPacketHeader& header,
        std::span<const std::byte> payload) override;

    void on_audio_codec(protocol::CodecId codec) override;

    void on_audio_packet(
        const protocol::MediaPacketHeader& header,
        std::span<const std::byte> payload) override;

    void on_stream_reset() override;

private:
    struct VideoWorkItem {
        enum class Kind : std::uint8_t {
            Format,
            Packet,
            QueueOverflowGate,
            Reset,
        };
        Kind kind = Kind::Packet;
        protocol::CodecId codec = protocol::CodecId::Disabled;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::int64_t pts_us = 0;
        bool is_config = false;
        bool is_keyframe = false;
        std::vector<std::byte> payload;
    };

    struct AudioWorkItem {
        enum class Kind : std::uint8_t {
            Codec,
            Packet,
            Reset,
        };
        Kind kind = Kind::Packet;
        protocol::CodecId codec = protocol::CodecId::Disabled;
        std::int64_t pts_us = 0;
        bool is_config = false;
        std::vector<std::byte> payload;
    };

    void video_decode_loop(std::stop_token stop_token);
    void audio_decode_loop(std::stop_token stop_token);

    void push_wake_event() noexcept;
    void handle_sdl_events(
        SDL_Window* window,
        SDL_Renderer* renderer,
        int wait_timeout_ms,
        bool& running,
        bool& needs_redraw);
    [[nodiscard]] bool upload_frame_to_texture(
        SDL_Renderer* renderer,
        SDL_Window* window,
        const DecodedVideoFrame& frame,
        SDL_Texture*& texture,
        int& tex_w,
        int& tex_h,
        AVPixelFormat& tex_fmt,
        bool& window_sized_once);
    void fit_window_to_aspect(SDL_Window* window, int content_w, int content_h);
    void render_scene(
        SDL_Renderer* renderer,
        SDL_Texture* texture,
        int tex_w,
        int tex_h);
    void set_muted(bool muted);

    NativeViewerConfig config_;
    NativeControlCallbacks callbacks_;
    NativeStatsTracker stats_;

    std::atomic<bool> quit_requested_{false};
    std::atomic<bool> sdl_active_{false};
    std::atomic<bool> wake_posted_{false};
    std::atomic<bool> status_dirty_{false};
    std::atomic<bool> wifi_transport_active_{false};
    std::atomic<bool> show_hud_{true};
    std::atomic<bool> muted_{false};
    std::atomic<bool> screen_power_on_{true};
    std::uint32_t wake_event_type_ = 0;

    // Video decode thread state.
    std::mutex video_queue_mutex_;
    std::condition_variable video_queue_cv_;
    std::deque<VideoWorkItem> video_queue_;
    bool video_stopping_ = false;
    bool queue_overflow_reset_sent_ = false;
    std::jthread video_thread_;

    // Audio decode thread state.
    std::mutex audio_queue_mutex_;
    std::condition_variable audio_queue_cv_;
    std::deque<AudioWorkItem> audio_queue_;
    bool audio_stopping_ = false;
    std::jthread audio_thread_;
    SDL_AudioStream* audio_stream_ = nullptr; // Owned by run() lifetime; accessed by audio_thread_ while joined before destroy.
    std::mutex audio_stream_mutex_;

    WifiFramePacer<DecodedVideoFrame> frame_pacer_;

    // Main-thread presentation & input state.
    ViewportRect last_dst_rect_{};
    std::uint32_t current_video_w_ = 0;
    std::uint32_t current_video_h_ = 0;
    bool pointer_down_ = false;
    bool has_drawn_frame_ = false;

    mutable std::mutex status_mutex_;
    std::string status_state_{"idle"};
    std::string status_device_;
    std::string status_transport_;
    std::string status_message_{"Plug in your Android phone via USB — native video & audio start automatically."};
    NativeStatsSnapshot cached_snapshot_;

    // Main-thread cached sidebar render target (rebuilt only when status/stats/layout change).
    SDL_Texture* sidebar_cache_ = nullptr;
    int sidebar_cache_w_ = 0;
    int sidebar_cache_h_ = 0;
    bool sidebar_cache_valid_ = false;
    bool sidebar_cache_live_ = false;
    bool sidebar_cache_usable_ = true;
};

} // namespace works::dreamteam::xiascreen::native
