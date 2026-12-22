#include "studio/studio_broadcast.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
}

namespace works::dreamteam::xiascreen::studio {

namespace {

struct RedactedLogState {
    std::mutex mutex;
    std::vector<std::string> active_secrets;
    std::function<void(std::string_view)> observer;
    bool installed = false;
};

RedactedLogState& log_state() {
    static RedactedLogState s;
    return s;
}

class ScopedLogSecret {
public:
    explicit ScopedLogSecret(std::string_view secret) {
        if (secret.size() < 4U) {
            return;
        }
        secret_.assign(secret);
        auto& st = log_state();
        std::lock_guard<std::mutex> lock(st.mutex);
        st.active_secrets.push_back(secret_);
        registered_ = true;
    }

    ~ScopedLogSecret() {
        if (registered_) {
            auto& st = log_state();
            std::lock_guard<std::mutex> lock(st.mutex);
            for (auto it = st.active_secrets.begin(); it != st.active_secrets.end(); ++it) {
                if (*it == secret_) {
                    secure_zero(*it);
                    st.active_secrets.erase(it);
                    break;
                }
            }
        }
        secure_zero(secret_);
    }

private:
    std::string secret_;
    bool registered_ = false;
};

void redacted_ffmpeg_log_cb(void* avcl, int level, const char* fmt, va_list vl) {
    if (level > av_log_get_level()) {
        return;
    }
    char raw_line[2048];
    int print_prefix = 1;
    const int n = av_log_format_line2(avcl, level, fmt, vl, raw_line, static_cast<int>(sizeof(raw_line)), &print_prefix);
    if (n <= 0) {
        return;
    }
    const std::size_t len = std::min<std::size_t>(static_cast<std::size_t>(n), sizeof(raw_line) - 1U);
    raw_line[len] = '\0';

    std::string scrubbed;
    std::function<void(std::string_view)> obs;
    {
        auto& st = log_state();
        std::lock_guard<std::mutex> lock(st.mutex);
        scrubbed = redact_secrets_in_text(std::string_view(raw_line, len), st.active_secrets);
        obs = st.observer;
    }
    if (!scrubbed.empty()) {
        (void)std::fwrite(scrubbed.data(), 1U, scrubbed.size(), stderr);
        (void)std::fflush(stderr);
    }
    if (obs) {
        obs(scrubbed);
    }
}

[[nodiscard]] std::int64_t steady_now_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] bool has_output_protocol(std::string_view target) noexcept {
    void* opaque = nullptr;
    while (const char* name = avio_enum_protocols(&opaque, 1)) {
        if (target == name) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] const std::array<std::string_view, 5>& candidate_h264_encoders() noexcept {
#if defined(_WIN32)
    static constexpr std::array<std::string_view, 5> kWin = {
        "h264_nvenc", "h264_amf", "h264_qsv", "h264_mf", "libx264"};
    return kWin;
#else
    static constexpr std::array<std::string_view, 5> kLinux = {
        "h264_vaapi", "h264_nvenc", "h264_qsv", "libx264", "libopenh264"};
    return kLinux;
#endif
}

} // namespace

void install_redacted_ffmpeg_log_callback() {
    auto& st = log_state();
    std::lock_guard<std::mutex> lock(st.mutex);
    if (!st.installed) {
        av_log_set_callback(&redacted_ffmpeg_log_cb);
        st.installed = true;
    }
}

void set_ffmpeg_log_observer_for_test(std::function<void(std::string_view)> observer) {
    install_redacted_ffmpeg_log_callback();
    auto& st = log_state();
    std::lock_guard<std::mutex> lock(st.mutex);
    st.observer = std::move(observer);
}

StudioCapabilities probe_studio_capabilities() {
    StudioCapabilities caps;
    for (const auto name : candidate_h264_encoders()) {
        if (avcodec_find_encoder_by_name(std::string(name).c_str()) != nullptr) {
            caps.video_encoders.emplace_back(name);
        }
    }
    if (!caps.video_encoders.empty()) {
        // Report libx264 as guaranteed fallback if present; hardware encoders are attempted first at runtime.
        caps.preferred_video_encoder = caps.video_encoders.front();
    } else if (const AVCodec* generic = avcodec_find_encoder(AV_CODEC_ID_H264)) {
        caps.video_encoders.emplace_back(generic->name);
        caps.preferred_video_encoder = generic->name;
    }

    if (const AVCodec* aac = avcodec_find_encoder(AV_CODEC_ID_AAC)) {
        caps.audio_encoder = aac->name;
    }

    caps.rtmps_supported = has_output_protocol("rtmps");
    caps.rtmp_supported = has_output_protocol("rtmp");
    caps.flv_muxer_supported = (av_guess_format("flv", nullptr, nullptr) != nullptr);

    const auto hwdec = native::probe_platform_hwdec();
    caps.hw_decode_available = hwdec.available;
    caps.hw_decode_backend = hwdec.backend;

    caps.broadcast_ready =
        !caps.video_encoders.empty() && !caps.audio_encoder.empty() && caps.flv_muxer_supported && caps.rtmps_supported;
    return caps;
}

std::string_view to_string(BroadcastState state) noexcept {
    switch (state) {
        case BroadcastState::Idle: return "idle";
        case BroadcastState::Connecting: return "connecting";
        case BroadcastState::Live: return "live";
        case BroadcastState::Stopping: return "stopping";
        case BroadcastState::Error: return "error";
    }
    return "idle";
}

StudioBroadcaster::StudioBroadcaster(StateCallback on_state) : on_state_(std::move(on_state)) {}

StudioBroadcaster::~StudioBroadcaster() {
    stop();
}

int StudioBroadcaster::avio_interrupt_cb(void* opaque) noexcept {
    auto* self = static_cast<StudioBroadcaster*>(opaque);
    if (!self) {
        return 1;
    }
    if (self->stop_requested_.load(std::memory_order_acquire)) {
        return 1;
    }
    const std::int64_t deadline = self->io_deadline_ms_.load(std::memory_order_acquire);
    if (deadline > 0 && steady_now_ms() >= deadline) {
        return 1;
    }
    return 0;
}

bool StudioBroadcaster::start(BroadcastConfig cfg, std::string& error_out) {
    install_redacted_ffmpeg_log_callback();
    stop();

    ValidatedDestination dest;
    if (!validate_broadcast_destination(cfg.base_url, cfg.stream_key, cfg.allow_loopback_rtmp, dest, error_out)) {
        secure_zero(cfg.base_url);
        secure_zero(cfg.stream_key);
        return false;
    }

    cfg.width = std::clamp(cfg.width & ~1, 320, 3840);
    cfg.height = std::clamp(cfg.height & ~1, 240, 3840);
    cfg.fps = std::clamp(cfg.fps, 15, 60);
    cfg.video_bitrate_kbps = std::clamp(cfg.video_bitrate_kbps, 500, 25000);
    cfg.audio_bitrate_kbps = std::clamp(cfg.audio_bitrate_kbps, 64, 320);
    cfg.keyframe_interval_sec = std::clamp(cfg.keyframe_interval_sec, 1, 4);
    cfg.io_timeout_ms = std::clamp(cfg.io_timeout_ms, 1000, 20000);

    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        video_q_.clear();
        audio_q_.clear();
        force_keyframe_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        stats_ = BroadcastStats{};
        stats_.state = BroadcastState::Connecting;
    }

    stop_requested_.store(false, std::memory_order_release);
    live_.store(false, std::memory_order_release);
    io_deadline_ms_.store(0, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    set_state(BroadcastState::Connecting, "Connecting to " + dest.redacted_url);

    worker_ = std::thread([this, c = std::move(cfg), d = std::move(dest)]() mutable {
        worker_loop(std::move(c), std::move(d));
    });
    return true;
}

void StudioBroadcaster::stop() {
    live_.store(false, std::memory_order_release);
    stop_requested_.store(true, std::memory_order_release);
    queue_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        video_q_.clear();
        audio_q_.clear();
    }
}

void StudioBroadcaster::push_video_yuv420p(native::AvFramePtr frame, std::int64_t pts_us) {
    if (!frame || !live_.load(std::memory_order_acquire) ||
        !running_.load(std::memory_order_acquire) || stop_requested_.load(std::memory_order_acquire)) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    bool dropped = false;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        while (video_q_.size() >= kMaxPendingVideoFrames) {
            video_q_.pop_front();
            dropped = true;
            force_keyframe_ = true;
        }
        video_q_.push_back(PendingVideo{.frame = std::move(frame), .pts_us = pts_us, .enqueued_at = now});
    }
    if (dropped) {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++stats_.video_frames_dropped;
    }
    queue_cv_.notify_one();
}

void StudioBroadcaster::push_audio_pcm_48k_stereo(std::span<const float> interleaved, std::int64_t pts_us) {
    if (interleaved.empty() || !live_.load(std::memory_order_acquire) ||
        !running_.load(std::memory_order_acquire) || stop_requested_.load(std::memory_order_acquire)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        while (audio_q_.size() >= kMaxPendingAudioFrames) {
            audio_q_.pop_front();
        }
        PendingAudio item;
        item.interleaved.assign(interleaved.begin(), interleaved.end());
        item.pts_us = pts_us;
        audio_q_.push_back(std::move(item));
    }
    queue_cv_.notify_one();
}

BroadcastStats StudioBroadcaster::stats() const {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    auto copy = stats_;
    if (copy.state == BroadcastState::Live && live_since_.time_since_epoch().count() > 0) {
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - live_since_).count();
        copy.duration_sec = std::max(0.0, sec);
        if (sec > 0.25) {
            copy.bitrate_kbps = (static_cast<double>(copy.bytes_sent) * 8.0 / 1000.0) / sec;
        }
    }
    return copy;
}

void StudioBroadcaster::set_state(BroadcastState state, std::string_view message) {
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        stats_.state = state;
        if (state == BroadcastState::Error) {
            stats_.last_error.assign(message);
        } else if (state == BroadcastState::Live) {
            stats_.last_error.clear();
            live_since_ = std::chrono::steady_clock::now();
        }
    }
    if (on_state_) {
        on_state_(state, message);
    }
}

bool StudioBroadcaster::open_video_encoder(
    const BroadcastConfig& cfg,
    native::AvCodecContextPtr& ctx_out,
    native::AvBufferRefPtr& hw_dev_out,
    std::string& encoder_name_out,
    std::string& error_out) {
    std::string last_err = "No H.264 encoder available";
    for (const auto cand_name : candidate_h264_encoders()) {
        const std::string name_str(cand_name);
        const AVCodec* codec = avcodec_find_encoder_by_name(name_str.c_str());
        if (!codec) {
            continue;
        }
        native::AvBufferRefPtr hw_dev;
        const bool is_vaapi = (cand_name == "h264_vaapi");
        if (is_vaapi) {
            AVBufferRef* raw_hw = nullptr;
            if (av_hwdevice_ctx_create(&raw_hw, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0) < 0 || !raw_hw) {
                continue;
            }
            hw_dev.reset(raw_hw);
        }

        native::AvCodecContextPtr ctx(avcodec_alloc_context3(codec));
        if (!ctx) {
            continue;
        }
        ctx->width = cfg.width;
        ctx->height = cfg.height;
        ctx->time_base = AVRational{1, 1000000};
        ctx->framerate = AVRational{cfg.fps, 1};
        ctx->gop_size = cfg.fps * cfg.keyframe_interval_sec;
        ctx->max_b_frames = 0;
        ctx->bit_rate = static_cast<std::int64_t>(cfg.video_bitrate_kbps) * 1000LL;
        ctx->rc_max_rate = ctx->bit_rate;
        ctx->rc_buffer_size = ctx->bit_rate;
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        ctx->colorspace = AVCOL_SPC_BT709;
        ctx->color_range = AVCOL_RANGE_MPEG;

        if (is_vaapi) {
            AVBufferRef* frames_ref = av_hwframe_ctx_alloc(hw_dev.get());
            if (!frames_ref) {
                continue;
            }
            auto* fc = reinterpret_cast<AVHWFramesContext*>(frames_ref->data);
            fc->format = AV_PIX_FMT_VAAPI;
            fc->sw_format = AV_PIX_FMT_NV12;
            fc->width = cfg.width;
            fc->height = cfg.height;
            fc->initial_pool_size = 8;
            if (av_hwframe_ctx_init(frames_ref) < 0) {
                av_buffer_unref(&frames_ref);
                continue;
            }
            ctx->pix_fmt = AV_PIX_FMT_VAAPI;
            ctx->hw_frames_ctx = frames_ref;
        } else {
            ctx->pix_fmt = AV_PIX_FMT_YUV420P;
        }

        AVDictionary* opts = nullptr;
        if (cand_name == "libx264") {
            av_dict_set(&opts, "preset", "veryfast", 0);
            av_dict_set(&opts, "tune", "zerolatency", 0);
            av_dict_set(&opts, "profile", "main", 0);
        } else if (cand_name == "h264_nvenc") {
            av_dict_set(&opts, "preset", "p4", 0);
            av_dict_set(&opts, "tune", "ll", 0);
            av_dict_set(&opts, "rc", "cbr", 0);
        }

        const int ret = avcodec_open2(ctx.get(), codec, &opts);
        av_dict_free(&opts);
        if (ret == 0) {
            ctx_out = std::move(ctx);
            hw_dev_out = std::move(hw_dev);
            encoder_name_out = name_str;
            return true;
        }
        last_err = name_str + ": " + native::av_error_string(ret);
    }
    error_out = "Failed to open H.264 encoder (" + last_err + ")";
    return false;
}

bool StudioBroadcaster::open_audio_encoder(
    const BroadcastConfig& cfg,
    native::AvCodecContextPtr& ctx_out,
    std::string& error_out) {
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        error_out = "FFmpeg AAC encoder unavailable";
        return false;
    }
    native::AvCodecContextPtr ctx(avcodec_alloc_context3(codec));
    if (!ctx) {
        error_out = "Failed to allocate AAC encoder context";
        return false;
    }
    ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    ctx->sample_rate = 48000;
    av_channel_layout_default(&ctx->ch_layout, 2);
    ctx->bit_rate = static_cast<std::int64_t>(cfg.audio_bitrate_kbps) * 1000LL;
    ctx->time_base = AVRational{1, 48000};
    ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    const int ret = avcodec_open2(ctx.get(), codec, nullptr);
    if (ret < 0) {
        error_out = "Failed to open AAC encoder: " + native::av_error_string(ret);
        return false;
    }
    ctx_out = std::move(ctx);
    return true;
}

bool StudioBroadcaster::encode_and_write_video(
    AVFormatContext* fmt_ctx,
    AVStream* stream,
    AVCodecContext* enc,
    AVFrame* yuv_frame,
    std::int64_t pts_us,
    bool force_keyframe,
    AVPacket* pkt,
    native::AvFramePtr& vaapi_nv12_staging,
    std::int64_t& last_dts,
    std::string& error_out) {
    native::AvFramePtr upload_frame;
    AVFrame* frame_to_send = yuv_frame;

    if (enc->pix_fmt == AV_PIX_FMT_VAAPI && enc->hw_frames_ctx) {
        native::AvFramePtr hw(av_frame_alloc());
        if (!hw) {
            error_out = "Failed to allocate VA-API hw frame";
            return false;
        }
        AVFrame* nv12_src = yuv_frame;
        if (yuv_frame->format != AV_PIX_FMT_NV12) {
            if (!vaapi_nv12_staging || vaapi_nv12_staging->width != yuv_frame->width ||
                vaapi_nv12_staging->height != yuv_frame->height) {
                vaapi_nv12_staging.reset(av_frame_alloc());
                if (!vaapi_nv12_staging) {
                    error_out = "Failed to allocate VA-API NV12 staging frame";
                    return false;
                }
                vaapi_nv12_staging->format = AV_PIX_FMT_NV12;
                vaapi_nv12_staging->width = yuv_frame->width;
                vaapi_nv12_staging->height = yuv_frame->height;
                if (av_frame_get_buffer(vaapi_nv12_staging.get(), 32) < 0) {
                    vaapi_nv12_staging.reset();
                    error_out = "Failed to allocate NV12 staging buffer";
                    return false;
                }
            }
            if (av_frame_make_writable(vaapi_nv12_staging.get()) < 0) {
                error_out = "Failed to make NV12 staging frame writable";
                return false;
            }
            for (int y = 0; y < yuv_frame->height; ++y) {
                std::memcpy(
                    vaapi_nv12_staging->data[0] + y * vaapi_nv12_staging->linesize[0],
                    yuv_frame->data[0] + y * yuv_frame->linesize[0],
                    static_cast<std::size_t>(yuv_frame->width));
            }
            const int half_h = yuv_frame->height / 2;
            const int half_w = yuv_frame->width / 2;
            for (int y = 0; y < half_h; ++y) {
                const uint8_t* u = yuv_frame->data[1] + y * yuv_frame->linesize[1];
                const uint8_t* v = yuv_frame->data[2] + y * yuv_frame->linesize[2];
                uint8_t* uv = vaapi_nv12_staging->data[1] + y * vaapi_nv12_staging->linesize[1];
                for (int x = 0; x < half_w; ++x) {
                    uv[x * 2] = u[x];
                    uv[x * 2 + 1] = v[x];
                }
            }
            nv12_src = vaapi_nv12_staging.get();
        }
        if (av_hwframe_get_buffer(enc->hw_frames_ctx, hw.get(), 0) < 0 ||
            av_hwframe_transfer_data(hw.get(), nv12_src, 0) < 0) {
            error_out = "VA-API frame upload failed";
            return false;
        }
        hw->pts = pts_us;
        hw->pict_type = force_keyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
        upload_frame = std::move(hw);
        frame_to_send = upload_frame.get();
    } else {
        yuv_frame->pts = pts_us;
        yuv_frame->pict_type = force_keyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    }

    int ret = avcodec_send_frame(enc, frame_to_send);
    if (ret < 0) {
        error_out = "Video encode send failed: " + native::av_error_string(ret);
        return false;
    }

    while (ret >= 0) {
        if (stop_requested_.load(std::memory_order_acquire)) {
            return false;
        }
        av_packet_unref(pkt);
        ret = avcodec_receive_packet(enc, pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            return true;
        }
        if (ret < 0) {
            error_out = "Video encode receive failed: " + native::av_error_string(ret);
            return false;
        }
        av_packet_rescale_ts(pkt, enc->time_base, stream->time_base);
        if (pkt->dts == AV_NOPTS_VALUE) {
            pkt->dts = pkt->pts;
        }
        if (last_dts != AV_NOPTS_VALUE && pkt->dts <= last_dts) {
            pkt->dts = last_dts + 1;
        }
        if (pkt->pts < pkt->dts) {
            pkt->pts = pkt->dts;
        }
        last_dts = pkt->dts;
        pkt->stream_index = stream->index;
        const std::uint64_t sz = static_cast<std::uint64_t>(std::max(0, pkt->size));

        io_deadline_ms_.store(steady_now_ms() + 2000, std::memory_order_release);
        const int wret = av_interleaved_write_frame(fmt_ctx, pkt);
        io_deadline_ms_.store(0, std::memory_order_release);
        av_packet_unref(pkt);
        if (wret < 0) {
            error_out = "Broadcast video write failed: " + native::av_error_string(wret);
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            ++stats_.video_frames_sent;
            stats_.bytes_sent += sz;
        }
    }
    return true;
}

bool StudioBroadcaster::encode_and_write_audio(
    AVFormatContext* fmt_ctx,
    AVStream* stream,
    AVCodecContext* enc,
    std::span<const float> interleaved,
    std::int64_t pts_us,
    AVPacket* pkt,
    native::AvFramePtr& aac_frame_staging,
    std::int64_t& last_dts,
    std::string& error_out) {
    const int nb_samples = static_cast<int>(interleaved.size() / 2U);
    if (nb_samples <= 0) {
        return true;
    }

    if (!aac_frame_staging || aac_frame_staging->nb_samples != nb_samples ||
        aac_frame_staging->format != enc->sample_fmt || aac_frame_staging->sample_rate != enc->sample_rate) {
        aac_frame_staging.reset(av_frame_alloc());
        if (!aac_frame_staging) {
            error_out = "Failed to allocate audio frame";
            return false;
        }
        aac_frame_staging->format = enc->sample_fmt;
        aac_frame_staging->sample_rate = enc->sample_rate;
        av_channel_layout_copy(&aac_frame_staging->ch_layout, &enc->ch_layout);
        aac_frame_staging->nb_samples = nb_samples;
        if (av_frame_get_buffer(aac_frame_staging.get(), 0) < 0) {
            aac_frame_staging.reset();
            error_out = "Failed to allocate AAC input buffer";
            return false;
        }
    }
    if (av_frame_make_writable(aac_frame_staging.get()) < 0) {
        error_out = "Failed to make AAC frame writable";
        return false;
    }

    auto* left = reinterpret_cast<float*>(aac_frame_staging->data[0]);
    auto* right = reinterpret_cast<float*>(aac_frame_staging->data[1]);
    for (int i = 0; i < nb_samples; ++i) {
        left[i] = interleaved[static_cast<std::size_t>(i) * 2U];
        right[i] = interleaved[static_cast<std::size_t>(i) * 2U + 1U];
    }
    aac_frame_staging->pts = (pts_us * enc->sample_rate) / 1000000LL;

    int ret = avcodec_send_frame(enc, aac_frame_staging.get());
    if (ret < 0) {
        error_out = "Audio encode send failed: " + native::av_error_string(ret);
        return false;
    }

    while (ret >= 0) {
        if (stop_requested_.load(std::memory_order_acquire)) {
            return false;
        }
        av_packet_unref(pkt);
        ret = avcodec_receive_packet(enc, pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            return true;
        }
        if (ret < 0) {
            error_out = "Audio encode receive failed: " + native::av_error_string(ret);
            return false;
        }
        av_packet_rescale_ts(pkt, enc->time_base, stream->time_base);
        if (pkt->dts == AV_NOPTS_VALUE) {
            pkt->dts = pkt->pts;
        }
        if (last_dts != AV_NOPTS_VALUE && pkt->dts <= last_dts) {
            pkt->dts = last_dts + 1;
        }
        if (pkt->pts < pkt->dts) {
            pkt->pts = pkt->dts;
        }
        last_dts = pkt->dts;
        pkt->stream_index = stream->index;
        const std::uint64_t sz = static_cast<std::uint64_t>(std::max(0, pkt->size));

        io_deadline_ms_.store(steady_now_ms() + 2000, std::memory_order_release);
        const int wret = av_interleaved_write_frame(fmt_ctx, pkt);
        io_deadline_ms_.store(0, std::memory_order_release);
        av_packet_unref(pkt);
        if (wret < 0) {
            error_out = "Broadcast audio write failed: " + native::av_error_string(wret);
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            ++stats_.audio_frames_sent;
            stats_.bytes_sent += sz;
        }
    }
    return true;
}

void StudioBroadcaster::worker_loop(BroadcastConfig cfg, ValidatedDestination dest) {
    // Register secret for FFmpeg av_log redaction and wipe all secret buffers on EVERY exit path.
    ScopedLogSecret log_secret_guard(cfg.stream_key);
    struct SecretGuard {
        std::string& url;
        std::string& key;
        ~SecretGuard() {
            secure_zero(url);
            secure_zero(key);
        }
    } secret_guard{cfg.base_url, cfg.stream_key};

    native::AvCodecContextPtr video_enc;
    native::AvBufferRefPtr hw_dev;
    native::AvCodecContextPtr audio_enc;
    std::string enc_name;
    std::string err;

    if (!open_video_encoder(cfg, video_enc, hw_dev, enc_name, err)) {
        set_state(BroadcastState::Error, err);
        running_.store(false, std::memory_order_release);
        return;
    }
    if (!open_audio_encoder(cfg, audio_enc, err)) {
        set_state(BroadcastState::Error, err);
        running_.store(false, std::memory_order_release);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        stats_.video_encoder = enc_name;
        stats_.audio_encoder = audio_enc->codec ? audio_enc->codec->name : "aac";
    }

    // Allocate FLV output context with nullptr filename so fmt_ctx->url NEVER holds the stream key.
    AVFormatContext* raw_fmt = nullptr;
    if (avformat_alloc_output_context2(&raw_fmt, nullptr, cfg.muxer_format.c_str(), nullptr) < 0 || !raw_fmt) {
        set_state(BroadcastState::Error, "Failed to allocate FLV output context");
        running_.store(false, std::memory_order_release);
        return;
    }
    AvFormatContextPtr fmt_ctx(raw_fmt);
    // Flush every muxed FLV packet immediately so low-motion/static screens never stall in AVIO's 32 KiB buffer.
    fmt_ctx->flags |= AVFMT_FLAG_FLUSH_PACKETS;
    fmt_ctx->interrupt_callback.callback = &StudioBroadcaster::avio_interrupt_cb;
    fmt_ctx->interrupt_callback.opaque = this;

    AVStream* video_stream = avformat_new_stream(fmt_ctx.get(), nullptr);
    AVStream* audio_stream = avformat_new_stream(fmt_ctx.get(), nullptr);
    if (!video_stream || !audio_stream) {
        set_state(BroadcastState::Error, "Failed to create FLV output streams");
        running_.store(false, std::memory_order_release);
        return;
    }
    if (avcodec_parameters_from_context(video_stream->codecpar, video_enc.get()) < 0 ||
        avcodec_parameters_from_context(audio_stream->codecpar, audio_enc.get()) < 0) {
        set_state(BroadcastState::Error, "Failed to copy encoder parameters to FLV muxer");
        running_.store(false, std::memory_order_release);
        return;
    }
    video_stream->time_base = AVRational{1, 1000};
    audio_stream->time_base = AVRational{1, 1000};

    // Assemble full URL strictly in a short-lived local buffer, open AVIO, then immediately wipe it.
    std::string full_url = cfg.base_url;
    if (!full_url.empty() && full_url.back() != '/') {
        full_url.push_back('/');
    }
    full_url.append(cfg.stream_key);
    secure_zero(cfg.base_url);
    secure_zero(cfg.stream_key);

    AVDictionary* io_opts = nullptr;
    const std::string rw_us = std::to_string(static_cast<std::int64_t>(cfg.io_timeout_ms) * 1000LL);
    // Note: Do NOT set "timeout" on RTMP/RTMPS output (FFmpeg interprets timeout as listen=1!).
    av_dict_set(&io_opts, "rw_timeout", rw_us.c_str(), 0);
    av_dict_set(&io_opts, "tcp_nodelay", "1", 0);
    if (dest.is_tls) {
        // Enforce server certificate AND hostname verification on FFmpeg's nested tls protocol.
        av_dict_set(&io_opts, "tls_verify", "1", 0);
        if (!dest.host.empty()) {
            std::string verify_host = dest.host;
            if (verify_host.size() >= 2U && verify_host.front() == '[' && verify_host.back() == ']') {
                verify_host = verify_host.substr(1U, verify_host.size() - 2U);
            }
            av_dict_set(&io_opts, "verifyhost", verify_host.c_str(), 0);
        }
        if (!cfg.ca_file.empty()) {
            av_dict_set(&io_opts, "ca_file", cfg.ca_file.c_str(), 0);
        }
    }

    io_deadline_ms_.store(steady_now_ms() + cfg.io_timeout_ms, std::memory_order_release);
    const int open_ret = avio_open2(
        &fmt_ctx->pb, full_url.c_str(), AVIO_FLAG_WRITE, &fmt_ctx->interrupt_callback, &io_opts);
    io_deadline_ms_.store(0, std::memory_order_release);
    av_dict_free(&io_opts);
    secure_zero(full_url);

    if (open_ret < 0) {
        const std::string msg = stop_requested_.load(std::memory_order_acquire)
                                    ? std::string("Broadcast stopped while connecting")
                                    : ("Failed to connect to " + dest.redacted_url + " (" +
                                       native::av_error_string(open_ret) + ")");
        set_state(stop_requested_.load() ? BroadcastState::Idle : BroadcastState::Error, msg);
        running_.store(false, std::memory_order_release);
        return;
    }

    io_deadline_ms_.store(steady_now_ms() + cfg.io_timeout_ms, std::memory_order_release);
    const int hdr_ret = avformat_write_header(fmt_ctx.get(), nullptr);
    io_deadline_ms_.store(0, std::memory_order_release);
    if (hdr_ret < 0) {
        set_state(
            BroadcastState::Error,
            "Failed to initialize FLV stream on " + dest.redacted_url + " (" + native::av_error_string(hdr_ret) + ")");
        running_.store(false, std::memory_order_release);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        video_q_.clear();
        audio_q_.clear();
        force_keyframe_ = true;
    }
    live_.store(true, std::memory_order_release);
    set_state(BroadcastState::Live, "Broadcasting to " + dest.redacted_url + " (" + enc_name + ")");

    std::int64_t last_video_dts = AV_NOPTS_VALUE;
    std::int64_t last_audio_dts = AV_NOPTS_VALUE;
    bool stream_ok = true;
    native::AvPacketPtr reusable_pkt(av_packet_alloc());
    native::AvFramePtr vaapi_nv12_staging;
    native::AvFramePtr aac_frame_staging;
    if (!reusable_pkt) {
        set_state(BroadcastState::Error, "Failed to allocate broadcast AVPacket");
        live_.store(false, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        return;
    }

    while (!stop_requested_.load(std::memory_order_acquire) && stream_ok) {
        PendingVideo v_item;
        PendingAudio a_item;
        bool has_v = false;
        bool has_a = false;
        bool need_key = false;

        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait_for(lock, std::chrono::milliseconds{20}, [&]() {
                return stop_requested_.load(std::memory_order_acquire) || !video_q_.empty() || !audio_q_.empty();
            });
            if (stop_requested_.load(std::memory_order_acquire)) {
                break;
            }
            if (!audio_q_.empty()) {
                a_item = std::move(audio_q_.front());
                audio_q_.pop_front();
                has_a = true;
            }
            if (!video_q_.empty()) {
                const auto now = std::chrono::steady_clock::now();
                // Drop stale queued frames older than 250 ms to avoid latency buildup.
                while (video_q_.size() > 1U &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(now - video_q_.front().enqueued_at)
                               .count() > 250) {
                    video_q_.pop_front();
                    force_keyframe_ = true;
                    std::lock_guard<std::mutex> slock(stats_mutex_);
                    ++stats_.video_frames_dropped;
                }
                v_item = std::move(video_q_.front());
                video_q_.pop_front();
                has_v = true;
                need_key = force_keyframe_;
                force_keyframe_ = false;
            }
        }

        if (has_a) {
            if (!encode_and_write_audio(
                    fmt_ctx.get(), audio_stream, audio_enc.get(),
                    a_item.interleaved, a_item.pts_us, reusable_pkt.get(), aac_frame_staging,
                    last_audio_dts, err)) {
                stream_ok = false;
                break;
            }
        }
        if (has_v && v_item.frame) {
            if (!encode_and_write_video(
                    fmt_ctx.get(), video_stream, video_enc.get(),
                    v_item.frame.get(), v_item.pts_us, need_key, reusable_pkt.get(), vaapi_nv12_staging,
                    last_video_dts, err)) {
                stream_ok = false;
                break;
            }
        }
    }

    live_.store(false, std::memory_order_release);
    if (stream_ok && !stop_requested_.load(std::memory_order_acquire)) {
        io_deadline_ms_.store(steady_now_ms() + 1500, std::memory_order_release);
        av_write_trailer(fmt_ctx.get());
        io_deadline_ms_.store(0, std::memory_order_release);
    }

    fmt_ctx.reset();
    running_.store(false, std::memory_order_release);

    if (!stream_ok && !stop_requested_.load(std::memory_order_acquire)) {
        set_state(BroadcastState::Error, err);
    } else {
        set_state(BroadcastState::Idle, "Broadcast stopped");
    }
}

} // namespace works::dreamteam::xiascreen::studio
