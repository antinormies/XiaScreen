#include "native/sdl_native_viewer.hpp"
#include "platform/platform.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace works::dreamteam::xiascreen::native {

namespace {

constexpr std::size_t kMaxPendingVideoPackets = 120U;
constexpr std::size_t kMaxPendingAudioPackets = 48U;
constexpr int kAudioMaxQueuedMs = 90;
constexpr int kAudioBytesPerMs =
    (NativeAudioDecoder::kOutputSampleRate * NativeAudioDecoder::kOutputChannels * static_cast<int>(sizeof(float))) / 1000;

struct SdlWindowDeleter {
    void operator()(SDL_Window* w) const noexcept {
        if (w) {
            SDL_DestroyWindow(w);
        }
    }
};

struct SdlRendererDeleter {
    void operator()(SDL_Renderer* r) const noexcept {
        if (r) {
            SDL_DestroyRenderer(r);
        }
    }
};

struct SdlTextureDeleter {
    void operator()(SDL_Texture* t) const noexcept {
        if (t) {
            SDL_DestroyTexture(t);
        }
    }
};

struct SdlAudioStreamDeleter {
    void operator()(SDL_AudioStream* s) const noexcept {
        if (s) {
            SDL_DestroyAudioStream(s);
        }
    }
};

[[nodiscard]] SDL_Colorspace to_sdl_colorspace(AVColorSpace space, AVColorRange range) noexcept {
    const bool full = (range == AVCOL_RANGE_JPEG);
    switch (space) {
        case AVCOL_SPC_BT709:
        case AVCOL_SPC_RGB:
        case AVCOL_SPC_UNSPECIFIED:
        case AVCOL_SPC_YCGCO:
            return full ? SDL_COLORSPACE_BT709_FULL : SDL_COLORSPACE_BT709_LIMITED;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
            return full ? SDL_COLORSPACE_BT601_FULL : SDL_COLORSPACE_BT601_LIMITED;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:
            return full ? SDL_COLORSPACE_BT2020_FULL : SDL_COLORSPACE_BT2020_LIMITED;
        default:
            return SDL_COLORSPACE_BT709_LIMITED;
    }
}

[[nodiscard]] std::string format_fixed(double value, int decimals) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(decimals) << value;
    return oss.str();
}

} // namespace

SdlNativeViewer::SdlNativeViewer(NativeViewerConfig config, NativeControlCallbacks callbacks)
    : config_(std::move(config)),
      callbacks_(std::move(callbacks)),
      show_hud_(config_.show_hud),
      frame_pacer_(WifiPacerConfig{.target_delay_ms = config_.wifi_buffer_ms}) {}

SdlNativeViewer::~SdlNativeViewer() {
    request_quit();
    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        video_stopping_ = true;
    }
    video_queue_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        audio_stopping_ = true;
    }
    audio_queue_cv_.notify_all();
    if (video_thread_.joinable()) {
        video_thread_.request_stop();
        video_thread_.join();
    }
    if (audio_thread_.joinable()) {
        audio_thread_.request_stop();
        audio_thread_.join();
    }
}

void SdlNativeViewer::request_quit() noexcept {
    quit_requested_.store(true, std::memory_order_release);
    if (sdl_active_.load(std::memory_order_acquire)) {
        SDL_Event quit_ev{};
        quit_ev.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit_ev);
    }
}

NativeStatsSnapshot SdlNativeViewer::latest_stats() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return cached_snapshot_;
}

void SdlNativeViewer::push_wake_event() noexcept {
    if (!sdl_active_.load(std::memory_order_acquire) || wake_event_type_ == 0U) {
        return;
    }
    if (!wake_posted_.exchange(true, std::memory_order_acq_rel)) {
        SDL_Event ev{};
        ev.type = wake_event_type_;
        if (!SDL_PushEvent(&ev)) {
            wake_posted_.store(false, std::memory_order_release);
        }
    }
}

void SdlNativeViewer::on_session_status(
    std::string_view state,
    std::string_view device_name,
    std::string_view transport,
    std::string_view message) {
    const bool is_wifi = (transport == "wifi");
    wifi_transport_active_.store(is_wifi, std::memory_order_relaxed);
    const std::size_t dropped = frame_pacer_.set_wifi_smoothing(is_wifi);
    for (std::size_t i = 0; i < dropped; ++i) {
        stats_.record_skipped_frame();
    }

    stats_.set_session_meta(state, device_name, transport);
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        status_state_.assign(state);
        if (!device_name.empty() || state == "idle" || state == "reconnecting") {
            status_device_.assign(device_name);
        }
        status_transport_.assign(transport);
        status_message_.assign(message);
    }
    status_dirty_.store(true, std::memory_order_release);
    push_wake_event();
}

void SdlNativeViewer::on_video_format(
    protocol::CodecId codec,
    std::uint32_t width,
    std::uint32_t height) {
    stats_.set_video_codec(protocol::codec_name(codec));
    VideoWorkItem item;
    item.kind = VideoWorkItem::Kind::Format;
    item.codec = codec;
    item.width = width;
    item.height = height;

    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        if (video_stopping_) {
            return;
        }
        video_queue_.push_back(std::move(item));
        stats_.set_video_queue_depth(static_cast<std::uint32_t>(video_queue_.size()));
    }
    video_queue_cv_.notify_one();
}

void SdlNativeViewer::on_video_packet(
    const protocol::MediaPacketHeader& header,
    std::span<const std::byte> payload) {
    if (!header.is_config) {
        stats_.record_ingress_video(payload.size());
    }

    VideoWorkItem item;
    item.kind = VideoWorkItem::Kind::Packet;
    item.pts_us = static_cast<std::int64_t>(header.pts_us);
    item.is_config = header.is_config;
    item.is_keyframe = header.is_keyframe;
    item.payload.assign(payload.begin(), payload.end());

    bool need_reset_request = false;
    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        if (video_stopping_) {
            return;
        }
        if (video_queue_.size() >= kMaxPendingVideoPackets && !header.is_config) {
            // Shed catastrophic pre-decode backlog safely: drop queued non-config packets
            // and wait for a fresh keyframe rather than breaking the H.264 reference chain.
            std::deque<VideoWorkItem> preserved;
            for (auto& existing : video_queue_) {
                if (existing.kind != VideoWorkItem::Kind::Packet || existing.is_config) {
                    preserved.push_back(std::move(existing));
                }
            }
            video_queue_ = std::move(preserved);

            VideoWorkItem gate;
            gate.kind = VideoWorkItem::Kind::QueueOverflowGate;
            video_queue_.push_back(std::move(gate));

            if (!queue_overflow_reset_sent_) {
                queue_overflow_reset_sent_ = true;
                need_reset_request = true;
            }
        }
        if (header.is_keyframe) {
            queue_overflow_reset_sent_ = false;
        }
        video_queue_.push_back(std::move(item));
        stats_.set_video_queue_depth(static_cast<std::uint32_t>(video_queue_.size()));
    }
    video_queue_cv_.notify_one();

    if (need_reset_request && callbacks_.on_request_reset_video) {
        callbacks_.on_request_reset_video();
    }
}

void SdlNativeViewer::on_audio_codec(protocol::CodecId codec) {
    if (codec == protocol::CodecId::Disabled || codec == protocol::CodecId::ConfigError) {
        stats_.set_audio_state(AudioOutputState::Disabled);
        stats_.set_audio_buffered_ms(0);
    }

    AudioWorkItem item;
    item.kind = AudioWorkItem::Kind::Codec;
    item.codec = codec;
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        if (audio_stopping_) {
            return;
        }
        audio_queue_.push_back(std::move(item));
    }
    audio_queue_cv_.notify_one();
}

void SdlNativeViewer::on_audio_packet(
    const protocol::MediaPacketHeader& header,
    std::span<const std::byte> payload) {
    AudioWorkItem item;
    item.kind = AudioWorkItem::Kind::Packet;
    item.pts_us = static_cast<std::int64_t>(header.pts_us);
    item.is_config = header.is_config;
    item.payload.assign(payload.begin(), payload.end());

    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        if (audio_stopping_) {
            return;
        }
        if (!header.is_config && audio_queue_.size() >= kMaxPendingAudioPackets) {
            // Drop oldest non-config audio packet to keep latency tightly bounded.
            for (auto it = audio_queue_.begin(); it != audio_queue_.end(); ++it) {
                if (it->kind == AudioWorkItem::Kind::Packet && !it->is_config) {
                    audio_queue_.erase(it);
                    break;
                }
            }
        }
        audio_queue_.push_back(std::move(item));
    }
    audio_queue_cv_.notify_one();
}

void SdlNativeViewer::on_stream_reset() {
    stats_.reset_stream();
    frame_pacer_.clear();

    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        if (!video_stopping_) {
            video_queue_.clear();
            queue_overflow_reset_sent_ = false;
            VideoWorkItem reset_item;
            reset_item.kind = VideoWorkItem::Kind::Reset;
            video_queue_.push_back(std::move(reset_item));
        }
    }
    video_queue_cv_.notify_one();

    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        if (!audio_stopping_) {
            audio_queue_.clear();
            AudioWorkItem reset_item;
            reset_item.kind = AudioWorkItem::Kind::Reset;
            audio_queue_.push_back(std::move(reset_item));
        }
    }
    audio_queue_cv_.notify_one();
    status_dirty_.store(true, std::memory_order_release);
    push_wake_event();
}

void SdlNativeViewer::video_decode_loop(std::stop_token stop_token) {
    NativeVideoDecoder decoder(config_.hwdec);
    VideoConfigMerger merger;
    std::vector<std::byte> merged_packet;
    std::vector<DecodedVideoFrame> decoded_batch;
    decoded_batch.reserve(4U);

    protocol::CodecId active_codec = protocol::CodecId::Disabled;
    std::uint32_t active_w = 0;
    std::uint32_t active_h = 0;

    while (!stop_token.stop_requested()) {
        VideoWorkItem item;
        {
            std::unique_lock<std::mutex> lock(video_queue_mutex_);
            video_queue_cv_.wait(lock, [&]() {
                return video_stopping_ || stop_token.stop_requested() || !video_queue_.empty();
            });
            if (video_stopping_ || stop_token.stop_requested()) {
                break;
            }
            item = std::move(video_queue_.front());
            video_queue_.pop_front();
            stats_.set_video_queue_depth(static_cast<std::uint32_t>(video_queue_.size()));
        }

        if (item.kind == VideoWorkItem::Kind::QueueOverflowGate) {
            merger.require_keyframe();
            continue;
        }

        if (item.kind == VideoWorkItem::Kind::Reset) {
            merger.reset();
            decoder.close();
            frame_pacer_.clear();
            active_codec = protocol::CodecId::Disabled;
            active_w = 0;
            active_h = 0;
            continue;
        }

        if (item.kind == VideoWorkItem::Kind::Format) {
            if (item.codec == active_codec && item.width == active_w && item.height == active_h && decoder.is_open()) {
                continue;
            }
            std::string err;
            if (!decoder.open(item.codec, item.width, item.height, err)) {
                std::cerr << "[xiascreen-native] Video decoder open failed: " << err << "\n";
                stats_.set_decoder_backend("error");
                continue;
            }
            active_codec = item.codec;
            active_w = item.width;
            active_h = item.height;
            merger.require_keyframe();
            stats_.set_decoder_backend(decoder.active_backend());
            std::cout << "[xiascreen-native] Video decoder active: "
                      << protocol::codec_name(item.codec) << " " << item.width << "x" << item.height
                      << " (" << decoder.active_backend() << ")\n";
            continue;
        }

        if (!merger.prepare(item.is_config, item.is_keyframe, item.payload, merged_packet)) {
            continue;
        }

        if (!decoder.is_open()) {
            // Fallback open if packets arrived before geometry metadata.
            std::string err;
            const auto fallback_codec =
                (active_codec != protocol::CodecId::Disabled) ? active_codec : protocol::CodecId::H264;
            if (!decoder.open(fallback_codec, active_w, active_h, err)) {
                continue;
            }
            stats_.set_decoder_backend(decoder.active_backend());
        }

        decoded_batch.clear();
        const auto t0 = std::chrono::steady_clock::now();
        std::string err;
        const bool ok = decoder.decode_into(merged_packet, item.pts_us, item.is_keyframe, decoded_batch, err);
        const auto elapsed_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0)
                .count());

        if (!ok) {
            std::cerr << "[xiascreen-native] Video decode error: " << err << "\n";
            merger.require_keyframe();
            if (callbacks_.on_request_reset_video) {
                callbacks_.on_request_reset_video();
            }
            continue;
        }

        stats_.set_decoder_backend(decoder.active_backend());

        for (auto& frame : decoded_batch) {
            stats_.record_decoded_frame(elapsed_us);
            const std::int64_t pts_us =
                (frame.pts_us != AV_NOPTS_VALUE) ? frame.pts_us : item.pts_us;
            const std::size_t dropped = frame_pacer_.push(std::move(frame), pts_us);
            for (std::size_t d = 0; d < dropped; ++d) {
                stats_.record_skipped_frame();
            }
            push_wake_event();
        }
    }
}

void SdlNativeViewer::audio_decode_loop(std::stop_token stop_token) {
    NativeAudioDecoder decoder;
    protocol::CodecId active_codec = protocol::CodecId::Opus;
    bool audio_disabled = false;
    std::vector<float> pcm_buf;
    pcm_buf.reserve(4096U);
    auto last_signal_time = std::chrono::steady_clock::time_point{};

    while (!stop_token.stop_requested()) {
        AudioWorkItem item;
        {
            std::unique_lock<std::mutex> lock(audio_queue_mutex_);
            audio_queue_cv_.wait(lock, [&]() {
                return audio_stopping_ || stop_token.stop_requested() || !audio_queue_.empty();
            });
            if (audio_stopping_ || stop_token.stop_requested()) {
                break;
            }
            item = std::move(audio_queue_.front());
            audio_queue_.pop_front();
        }

        if (item.kind == AudioWorkItem::Kind::Reset) {
            decoder.close();
            audio_disabled = false;
            std::lock_guard<std::mutex> slock(audio_stream_mutex_);
            if (audio_stream_) {
                SDL_ClearAudioStream(audio_stream_);
            }
            stats_.set_audio_buffered_ms(0);
            stats_.set_audio_state(AudioOutputState::Waiting);
            continue;
        }

        if (item.kind == AudioWorkItem::Kind::Codec) {
            active_codec = item.codec;
            if (item.codec == protocol::CodecId::Disabled || item.codec == protocol::CodecId::ConfigError) {
                audio_disabled = true;
                decoder.close();
                std::lock_guard<std::mutex> slock(audio_stream_mutex_);
                if (audio_stream_) {
                    SDL_ClearAudioStream(audio_stream_);
                }
                stats_.set_audio_buffered_ms(0);
                stats_.set_audio_state(AudioOutputState::Disabled);
            } else {
                audio_disabled = false;
            }
            continue;
        }

        if (audio_disabled) {
            continue;
        }

        if (item.is_config) {
            std::string err;
            if (!decoder.open(active_codec, item.payload, err)) {
                std::cerr << "[xiascreen-native] Audio decoder open failed: " << err << "\n";
                stats_.set_audio_state(AudioOutputState::Unavailable);
            }
            continue;
        }

        if (!decoder.is_open()) {
            std::string err;
            if (!decoder.open(active_codec, {}, err)) {
                stats_.set_audio_state(AudioOutputState::Unavailable);
                continue;
            }
        }

        bool has_signal = false;
        std::string err;
        if (!decoder.decode(item.payload, item.pts_us, pcm_buf, has_signal, err)) {
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        if (has_signal) {
            last_signal_time = now;
        }

        std::lock_guard<std::mutex> slock(audio_stream_mutex_);
        if (!audio_stream_) {
            stats_.set_audio_state(AudioOutputState::Unavailable);
            continue;
        }

        if (!pcm_buf.empty()) {
            const int queued_bytes = SDL_GetAudioStreamQueued(audio_stream_);
            const int max_queued_ms = wifi_transport_active_.load(std::memory_order_relaxed)
                                          ? std::max(kAudioMaxQueuedMs, static_cast<int>(config_.wifi_buffer_ms) + kAudioMaxQueuedMs)
                                          : kAudioMaxQueuedMs;
            const int max_bytes = max_queued_ms * kAudioBytesPerMs;
            if (queued_bytes > max_bytes) {
                // Clamp audio queue drift so live gameplay audio never falls behind video.
                SDL_ClearAudioStream(audio_stream_);
            }
            const int pcm_bytes = static_cast<int>(pcm_buf.size() * sizeof(float));
            SDL_PutAudioStreamData(audio_stream_, pcm_buf.data(), pcm_bytes);
            const int updated_queued = SDL_GetAudioStreamQueued(audio_stream_);
            const int buffered_ms = updated_queued > 0 ? (updated_queued / kAudioBytesPerMs) : 0;
            stats_.set_audio_buffered_ms(static_cast<std::uint32_t>(buffered_ms));
        }

        if (muted_.load(std::memory_order_relaxed)) {
            stats_.set_audio_state(AudioOutputState::Muted);
        } else if (last_signal_time.time_since_epoch().count() > 0 &&
                   (now - last_signal_time) <= std::chrono::milliseconds{800}) {
            stats_.set_audio_state(AudioOutputState::Playing);
        } else {
            stats_.set_audio_state(AudioOutputState::Quiet);
        }
    }
}

void SdlNativeViewer::set_muted(bool muted) {
    muted_.store(muted, std::memory_order_relaxed);
    std::lock_guard<std::mutex> slock(audio_stream_mutex_);
    if (audio_stream_) {
        SDL_SetAudioStreamGain(audio_stream_, muted ? 0.0f : 1.0f);
    }
    stats_.set_audio_state(muted ? AudioOutputState::Muted : AudioOutputState::Quiet);
}

void SdlNativeViewer::fit_window_to_aspect(SDL_Window* window, int content_w, int content_h) {
    if (!window || content_w <= 0 || content_h <= 0) {
        return;
    }
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    if ((flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) != 0U) {
        return;
    }

    int target_w = content_w;
    int target_h = content_h;

    SDL_Rect usable{};
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (display != 0U && SDL_GetDisplayUsableBounds(display, &usable)) {
        const int max_w = std::max(320, usable.w - 80);
        const int max_h = std::max(240, usable.h - 96);
        const double scale_w = static_cast<double>(max_w) / static_cast<double>(content_w);
        const double scale_h = static_cast<double>(max_h) / static_cast<double>(content_h);
        const double scale = std::min({1.0, scale_w, scale_h});
        target_w = std::max(320, static_cast<int>(std::lround(static_cast<double>(content_w) * scale)));
        target_h = std::max(240, static_cast<int>(std::lround(static_cast<double>(content_h) * scale)));
    }

    SDL_SetWindowSize(window, target_w, target_h);
}

bool SdlNativeViewer::upload_frame_to_texture(
    SDL_Renderer* renderer,
    SDL_Window* window,
    const DecodedVideoFrame& frame,
    SDL_Texture*& texture,
    int& tex_w,
    int& tex_h,
    AVPixelFormat& tex_fmt,
    bool& window_sized_once) {
    if (!frame.frame || frame.width <= 0 || frame.height <= 0) {
        return false;
    }

    const AVPixelFormat pix_fmt = frame.format;
    SDL_PixelFormat sdl_fmt = SDL_PIXELFORMAT_UNKNOWN;
    if (pix_fmt == AV_PIX_FMT_NV12) {
        sdl_fmt = SDL_PIXELFORMAT_NV12;
    } else if (pix_fmt == AV_PIX_FMT_YUV420P) {
        sdl_fmt = SDL_PIXELFORMAT_IYUV;
    } else {
        return false;
    }

    const bool dimensions_changed = (tex_w != frame.width || tex_h != frame.height);
    if (!texture || dimensions_changed || tex_fmt != pix_fmt) {
        if (texture) {
            SDL_DestroyTexture(texture);
            texture = nullptr;
        }

        const SDL_PropertiesID props = SDL_CreateProperties();
        if (props == 0U) {
            return false;
        }
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, static_cast<Sint64>(sdl_fmt));
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, frame.width);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, frame.height);
        SDL_SetNumberProperty(
            props,
            SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
            static_cast<Sint64>(to_sdl_colorspace(frame.colorspace, frame.color_range)));

        texture = SDL_CreateTextureWithProperties(renderer, props);
        SDL_DestroyProperties(props);
        if (!texture) {
            std::cerr << "[xiascreen-native] Failed to create SDL texture: " << SDL_GetError() << "\n";
            return false;
        }
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);

        const bool orientation_flipped =
            window_sized_once &&
            ((tex_w > tex_h) != (frame.width > frame.height));

        tex_w = frame.width;
        tex_h = frame.height;
        tex_fmt = pix_fmt;
        current_video_w_ = static_cast<std::uint32_t>(frame.width);
        current_video_h_ = static_cast<std::uint32_t>(frame.height);

        if (!window_sized_once || orientation_flipped) {
            fit_window_to_aspect(window, frame.width, frame.height);
            window_sized_once = true;
        }
    }

    const AVFrame* av = frame.frame.get();
    bool updated = false;
    if (pix_fmt == AV_PIX_FMT_NV12) {
        updated = SDL_UpdateNVTexture(
            texture,
            nullptr,
            av->data[0],
            av->linesize[0],
            av->data[1],
            av->linesize[1]);
    } else {
        updated = SDL_UpdateYUVTexture(
            texture,
            nullptr,
            av->data[0],
            av->linesize[0],
            av->data[1],
            av->linesize[1],
            av->data[2],
            av->linesize[2]);
    }

    return updated;
}

void SdlNativeViewer::handle_sdl_events(
    SDL_Window* window,
    SDL_Renderer* renderer,
    int wait_timeout_ms,
    bool& running,
    bool& needs_redraw) {
    SDL_Event ev{};
    const bool has_event = (wait_timeout_ms <= 0)
                               ? SDL_PollEvent(&ev)
                               : SDL_WaitEventTimeout(&ev, wait_timeout_ms);
    if (!has_event) {
        return;
    }

    do {
        if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            running = false;
            return;
        }
        if (ev.type == wake_event_type_) {
            wake_posted_.store(false, std::memory_order_release);
            continue;
        }

        if (ev.type == SDL_EVENT_WINDOW_RESIZED ||
            ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
            ev.type == SDL_EVENT_WINDOW_EXPOSED) {
            needs_redraw = true;
            continue;
        }

        if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
            const bool alt = (ev.key.mod & SDL_KMOD_ALT) != 0U;
            const bool ctrl = (ev.key.mod & SDL_KMOD_CTRL) != 0U;

            if (ev.key.key == SDLK_F3) {
                show_hud_.store(!show_hud_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                needs_redraw = true;
            } else if (ev.key.key == SDLK_F11 || (alt && ev.key.key == SDLK_RETURN)) {
                const bool is_fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0U;
                SDL_SetWindowFullscreen(window, !is_fs);
                needs_redraw = true;
            } else if (ev.key.key == SDLK_M && !ctrl) {
                set_muted(!muted_.load(std::memory_order_relaxed));
                needs_redraw = true;
            } else if (alt && ev.key.key == SDLK_O) {
                const bool next_on = !screen_power_on_.load(std::memory_order_relaxed);
                screen_power_on_.store(next_on, std::memory_order_relaxed);
                if (callbacks_.on_display_power) {
                    callbacks_.on_display_power(next_on);
                }
            } else if (alt && ev.key.key == SDLK_R) {
                if (callbacks_.on_rotate) {
                    callbacks_.on_rotate();
                }
            } else if (alt && ev.key.key == SDLK_Y) {
                if (callbacks_.on_pairing_decision) {
                    callbacks_.on_pairing_decision(true);
                }
            } else if (alt && ev.key.key == SDLK_N) {
                if (callbacks_.on_pairing_decision) {
                    callbacks_.on_pairing_decision(false);
                }
            } else if (alt && ev.key.key == SDLK_W) {
                if (callbacks_.on_switch_wifi) {
                    callbacks_.on_switch_wifi();
                }
            } else if (ctrl && ev.key.key == SDLK_Q) {
                running = false;
                return;
            } else if (ev.key.key == SDLK_ESCAPE && (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0U) {
                SDL_SetWindowFullscreen(window, false);
                needs_redraw = true;
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            if (ev.button.button == SDL_BUTTON_RIGHT) {
                if (callbacks_.on_back) {
                    callbacks_.on_back();
                }
                continue;
            }
            if (ev.button.button == SDL_BUTTON_MIDDLE) {
                if (callbacks_.on_keycode) {
                    callbacks_.on_keycode(3); // KEYCODE_HOME
                }
                continue;
            }
            if (ev.button.button == SDL_BUTTON_LEFT && current_video_w_ > 0U && current_video_h_ > 0U) {
                const auto pt = map_window_to_device(
                    ev.button.x,
                    ev.button.y,
                    last_dst_rect_,
                    current_video_w_,
                    current_video_h_,
                    false);
                if (pt.has_value() && callbacks_.on_touch) {
                    pointer_down_ = true;
                    callbacks_.on_touch(protocol::TouchEvent{
                        .action = protocol::AndroidMotionAction::Down,
                        .pointer_id = protocol::kPointerIdMouse,
                        .x = pt->x,
                        .y = pt->y,
                        .screen_width = static_cast<std::uint16_t>(current_video_w_),
                        .screen_height = static_cast<std::uint16_t>(current_video_h_),
                        .pressure = 1.0f,
                        .action_button = 1,
                        .buttons = 1,
                    });
                }
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_MOTION && pointer_down_) {
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            const auto pt = map_window_to_device(
                ev.motion.x,
                ev.motion.y,
                last_dst_rect_,
                current_video_w_,
                current_video_h_,
                true);
            if (pt.has_value() && callbacks_.on_touch) {
                callbacks_.on_touch(protocol::TouchEvent{
                    .action = protocol::AndroidMotionAction::Move,
                    .pointer_id = protocol::kPointerIdMouse,
                    .x = pt->x,
                    .y = pt->y,
                    .screen_width = static_cast<std::uint16_t>(current_video_w_),
                    .screen_height = static_cast<std::uint16_t>(current_video_h_),
                    .pressure = 1.0f,
                    .action_button = 0,
                    .buttons = 1,
                });
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT && pointer_down_) {
            pointer_down_ = false;
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            const auto pt = map_window_to_device(
                ev.button.x,
                ev.button.y,
                last_dst_rect_,
                current_video_w_,
                current_video_h_,
                true);
            if (pt.has_value() && callbacks_.on_touch) {
                callbacks_.on_touch(protocol::TouchEvent{
                    .action = protocol::AndroidMotionAction::Up,
                    .pointer_id = protocol::kPointerIdMouse,
                    .x = pt->x,
                    .y = pt->y,
                    .screen_width = static_cast<std::uint16_t>(current_video_w_),
                    .screen_height = static_cast<std::uint16_t>(current_video_h_),
                    .pressure = 0.0f,
                    .action_button = 1,
                    .buttons = 0,
                });
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_WHEEL && current_video_w_ > 0U && current_video_h_ > 0U) {
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            const auto pt = map_window_to_device(
                ev.wheel.mouse_x,
                ev.wheel.mouse_y,
                last_dst_rect_,
                current_video_w_,
                current_video_h_,
                false);
            if (pt.has_value() && callbacks_.on_scroll) {
                const float sign = (ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? -1.0f : 1.0f;
                callbacks_.on_scroll(protocol::ScrollEvent{
                    .x = pt->x,
                    .y = pt->y,
                    .screen_width = static_cast<std::uint16_t>(current_video_w_),
                    .screen_height = static_cast<std::uint16_t>(current_video_h_),
                    .h_scroll = std::clamp(ev.wheel.x * sign, -16.0f, 16.0f),
                    .v_scroll = std::clamp(ev.wheel.y * sign, -16.0f, 16.0f),
                    .buttons = 0,
                });
            }
        }
    } while (SDL_PollEvent(&ev));
}

void SdlNativeViewer::render_standby(SDL_Renderer* renderer, int out_w, int out_h) {
    std::string state;
    std::string message;
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        state = status_state_;
        message = status_message_;
    }

    const float cx = std::max(24.0f, static_cast<float>(out_w) * 0.5f - 240.0f);
    const float cy = std::max(40.0f, static_cast<float>(out_h) * 0.5f - 36.0f);

    SDL_SetRenderDrawColor(renderer, 238, 242, 248, 255);
    const std::string title =
        (state == "reconnecting") ? "XiaScreen Native - Reconnecting..."
        : (state == "connecting" || state == "streaming") ? "XiaScreen Native - Waiting for first frame..."
                                                          : "XiaScreen Native - Listening";
    SDL_RenderDebugText(renderer, cx, cy, title.c_str());

    SDL_SetRenderDrawColor(renderer, 168, 183, 206, 255);
    SDL_RenderDebugText(renderer, cx, cy + 20.0f, message.c_str());
    SDL_RenderDebugText(
        renderer,
        cx,
        cy + 44.0f,
        "Hotkeys: F3 HUD | M Mute | F11 Fullscreen | Alt+Y/N Approve/Reject Pairing");
}

void SdlNativeViewer::render_hud(SDL_Renderer* renderer, int out_w, int /*out_h*/) {
    NativeStatsSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        snap = cached_snapshot_;
    }

    const std::string res =
        (snap.width > 0U && snap.height > 0U)
            ? (std::to_string(snap.width) + "x" + std::to_string(snap.height))
            : "--";
    const std::string fps_in = snap.has_ingress_rate ? format_fixed(snap.ingress_fps, 1) : "--";
    const std::string fps_dec = snap.has_ingress_rate ? format_fixed(snap.decoded_fps, 1) : "--";
    const std::string fps_disp = snap.has_display_rate ? format_fixed(snap.displayed_fps, 1) : "--";
    const std::string fps_skip = snap.has_display_rate ? format_fixed(snap.skipped_fps, 1) : "--";
    const std::string mbps = snap.has_ingress_rate ? (format_fixed(snap.incoming_mbps, 2) + " Mbps") : "--";
    const std::string dec_ms = snap.has_ingress_rate ? (format_fixed(snap.avg_decode_ms, 2) + " ms") : "--";

    const std::string line1 =
        "NATIVE " + res +
        " | FPS in:" + fps_in + " dec:" + fps_dec + " disp:" + fps_disp + " skip:" + fps_skip +
        " | " + mbps;

    const std::string link =
        (snap.transport == "usb") ? "USB"
        : (snap.transport == "wifi") ? "Wi-Fi"
                                     : "--";
    const std::string codec = snap.video_codec.empty() ? "--" : snap.video_codec;
    const std::string audio_str =
        std::string(to_string(snap.audio_state)) +
        ((snap.audio_state == AudioOutputState::Playing || snap.audio_state == AudioOutputState::Quiet)
             ? (" (" + std::to_string(snap.audio_buffered_ms) + "ms)")
             : "");

    const std::string smooth_str =
        frame_pacer_.is_smoothing_active()
            ? (" buf:" + std::to_string(config_.wifi_buffer_ms) + "ms")
            : "";

    const std::string line2 =
        link + " " + codec + " [" + snap.decoder_backend + "/" + snap.renderer_name + "]" +
        " dec:" + dec_ms + " q:" + std::to_string(snap.video_queue_depth) + smooth_str +
        " | Audio: " + audio_str +
        " | F3 HUD  M Mute  Alt+O Screen";

    const float bar_w = std::min(static_cast<float>(out_w) - 16.0f, 820.0f);
    const SDL_FRect bg{8.0f, 8.0f, std::max(200.0f, bar_w), 40.0f};
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 11, 14, 20, 210);
    SDL_RenderFillRect(renderer, &bg);
    SDL_SetRenderDrawColor(renderer, 48, 58, 73, 255);
    SDL_RenderRect(renderer, &bg);

    SDL_SetRenderDrawColor(renderer, 238, 242, 248, 255);
    SDL_RenderDebugText(renderer, 16.0f, 16.0f, line1.c_str());
    SDL_SetRenderDrawColor(renderer, 155, 194, 255, 255);
    SDL_RenderDebugText(renderer, 16.0f, 32.0f, line2.c_str());
}

void SdlNativeViewer::render_scene(
    SDL_Renderer* renderer,
    SDL_Texture* texture,
    int tex_w,
    int tex_h) {
    int out_w = 0;
    int out_h = 0;
    SDL_GetRenderOutputSize(renderer, &out_w, &out_h);

    SDL_SetRenderDrawColor(renderer, 11, 14, 20, 255);
    SDL_RenderClear(renderer);

    if (texture && tex_w > 0 && tex_h > 0 && has_drawn_frame_) {
        last_dst_rect_ = compute_letterbox_rect(
            static_cast<float>(out_w),
            static_cast<float>(out_h),
            static_cast<std::uint32_t>(tex_w),
            static_cast<std::uint32_t>(tex_h));
        const SDL_FRect dst{last_dst_rect_.x, last_dst_rect_.y, last_dst_rect_.w, last_dst_rect_.h};
        SDL_RenderTexture(renderer, texture, nullptr, &dst);
    } else {
        last_dst_rect_ = {};
        render_standby(renderer, out_w, out_h);
    }

    if (show_hud_.load(std::memory_order_relaxed)) {
        render_hud(renderer, out_w, out_h);
    }

    SDL_RenderPresent(renderer);
}

bool SdlNativeViewer::run(std::string& error_out) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        error_out = std::string("SDL_Init failed: ") + SDL_GetError();
        return false;
    }

    struct SdlQuitGuard {
        ~SdlQuitGuard() { SDL_Quit(); }
    } quit_guard;

    wake_event_type_ = SDL_RegisterEvents(1);
    if (wake_event_type_ == 0U) {
        error_out = std::string("SDL_RegisterEvents failed: ") + SDL_GetError();
        return false;
    }

    std::unique_ptr<SDL_Window, SdlWindowDeleter> window(
        SDL_CreateWindow(
            config_.title.c_str(),
            1280,
            720,
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY));
    if (!window) {
        error_out = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
        return false;
    }

    std::unique_ptr<SDL_Renderer, SdlRendererDeleter> renderer(
        SDL_CreateRenderer(window.get(), nullptr));
    if (!renderer) {
        error_out = std::string("SDL_CreateRenderer failed: ") + SDL_GetError();
        return false;
    }

    (void)SDL_SetRenderVSync(renderer.get(), config_.vsync);
    const char* rname = SDL_GetRendererName(renderer.get());
    stats_.set_renderer_name(rname ? rname : "sdl3");

    std::cout << "[xiascreen-native] SDL3 renderer: " << (rname ? rname : "unknown")
              << " (vsync=" << config_.vsync << ", hwdec=" << to_string(config_.hwdec)
              << ", wifi-buffer=" << config_.wifi_buffer_ms << "ms)\n";

    // Open native low-latency 48 kHz stereo F32 playback stream (no browser autoplay restrictions).
    const SDL_AudioSpec audio_spec{
        .format = SDL_AUDIO_F32,
        .channels = NativeAudioDecoder::kOutputChannels,
        .freq = NativeAudioDecoder::kOutputSampleRate,
    };
    std::unique_ptr<SDL_AudioStream, SdlAudioStreamDeleter> audio_stream_owner(
        SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &audio_spec, nullptr, nullptr));
    if (audio_stream_owner) {
        (void)SDL_ResumeAudioStreamDevice(audio_stream_owner.get());
        std::lock_guard<std::mutex> slock(audio_stream_mutex_);
        audio_stream_ = audio_stream_owner.get();
    } else {
        std::cerr << "[xiascreen-native] Audio output unavailable: " << SDL_GetError() << "\n";
        stats_.set_audio_state(AudioOutputState::Unavailable);
    }

    {
        std::lock_guard<std::mutex> vlock(video_queue_mutex_);
        video_stopping_ = false;
    }
    {
        std::lock_guard<std::mutex> alock(audio_queue_mutex_);
        audio_stopping_ = false;
    }
    sdl_active_.store(true, std::memory_order_release);

    video_thread_ = std::jthread([this](std::stop_token st) { video_decode_loop(st); });
    audio_thread_ = std::jthread([this](std::stop_token st) { audio_decode_loop(st); });

    SDL_Texture* video_texture = nullptr;
    int tex_w = 0;
    int tex_h = 0;
    AVPixelFormat tex_fmt = AV_PIX_FMT_NONE;
    bool window_sized_once = false;
    auto last_stats_tick = std::chrono::steady_clock::now();

    // Draw initial standby frame immediately.
    render_scene(renderer.get(), nullptr, 0, 0);

    bool running = !quit_requested_.load(std::memory_order_acquire);
    while (running && !quit_requested_.load(std::memory_order_acquire)) {
        const auto loop_now = std::chrono::steady_clock::now();
        int wait_timeout_ms = 16;
        if (const auto next_due = frame_pacer_.next_present_time(); next_due.has_value()) {
            const auto rem_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    *next_due - loop_now)
                                    .count();
            if (rem_us <= 1500) {
                wait_timeout_ms = 0;
            } else {
                wait_timeout_ms =
                    static_cast<int>(std::clamp<std::int64_t>((rem_us - 1000) / 1000, 1, 16));
            }
        }

        bool needs_redraw = status_dirty_.exchange(false, std::memory_order_acq_rel);
        handle_sdl_events(window.get(), renderer.get(), wait_timeout_ms, running, needs_redraw);
        if (!running || quit_requested_.load(std::memory_order_acquire)) {
            break;
        }

        if (const auto due_after = frame_pacer_.next_present_time(); due_after.has_value()) {
            const auto after_now = std::chrono::steady_clock::now();
            const auto rem_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    *due_after - after_now)
                                    .count();
            if (rem_us > 0 && rem_us <= 2000) {
                platform::sleep_precise(std::chrono::microseconds{rem_us});
            }
        }

        // Check if session went idle/reconnecting after drawing frames -> clear stale frame cleanly.
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            if (has_drawn_frame_ && (status_state_ == "idle" || status_state_ == "reconnecting")) {
                has_drawn_frame_ = false;
                pointer_down_ = false;
                needs_redraw = true;
            }
        }

        DecodedVideoFrame latest_frame;
        if (frame_pacer_.try_pop_ready(std::chrono::steady_clock::now(), latest_frame)) {
            if (upload_frame_to_texture(
                    renderer.get(),
                    window.get(),
                    latest_frame,
                    video_texture,
                    tex_w,
                    tex_h,
                    tex_fmt,
                    window_sized_once)) {
                has_drawn_frame_ = true;
                stats_.record_displayed_frame(
                    static_cast<std::uint32_t>(latest_frame.width),
                    static_cast<std::uint32_t>(latest_frame.height));
                needs_redraw = true;
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - last_stats_tick >= std::chrono::milliseconds{500}) {
            last_stats_tick = now;
            const auto snap = stats_.sample(now);
            {
                std::lock_guard<std::mutex> lock(status_mutex_);
                cached_snapshot_ = snap;
            }
            if (show_hud_.load(std::memory_order_relaxed)) {
                needs_redraw = true;
            }
        }

        if (needs_redraw) {
            render_scene(renderer.get(), video_texture, tex_w, tex_h);
        }
    }

    // Teardown order: stop wake events, join worker threads before destroying SDL resources.
    sdl_active_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        video_stopping_ = true;
    }
    video_queue_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        audio_stopping_ = true;
    }
    audio_queue_cv_.notify_all();

    if (video_thread_.joinable()) {
        video_thread_.request_stop();
        video_thread_.join();
    }
    if (audio_thread_.joinable()) {
        audio_thread_.request_stop();
        audio_thread_.join();
    }

    {
        std::lock_guard<std::mutex> slock(audio_stream_mutex_);
        audio_stream_ = nullptr;
    }
    frame_pacer_.clear();
    if (video_texture) {
        SDL_DestroyTexture(video_texture);
    }
    return true;
}

} // namespace works::dreamteam::xiascreen::native
