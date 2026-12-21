#include "native/ffmpeg_decoders.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <thread>

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
}

namespace works::dreamteam::xiascreen::native {

namespace {

[[nodiscard]] AVCodecID to_av_codec_id(protocol::CodecId codec) noexcept {
    switch (codec) {
        case protocol::CodecId::H264:
            return AV_CODEC_ID_H264;
        case protocol::CodecId::H265:
            return AV_CODEC_ID_HEVC;
        case protocol::CodecId::Av1:
            return AV_CODEC_ID_AV1;
        case protocol::CodecId::Opus:
            return AV_CODEC_ID_OPUS;
        case protocol::CodecId::Aac:
            return AV_CODEC_ID_AAC;
        case protocol::CodecId::Flac:
            return AV_CODEC_ID_FLAC;
        case protocol::CodecId::Disabled:
        case protocol::CodecId::ConfigError:
        case protocol::CodecId::Raw:
            return AV_CODEC_ID_NONE;
    }
    return AV_CODEC_ID_NONE;
}

[[nodiscard]] AVHWDeviceType preferred_hw_device_type(HwDecPreference pref) noexcept {
    switch (pref) {
        case HwDecPreference::Software:
            return AV_HWDEVICE_TYPE_NONE;
        case HwDecPreference::Vaapi:
            return AV_HWDEVICE_TYPE_VAAPI;
        case HwDecPreference::D3d11va:
            return AV_HWDEVICE_TYPE_D3D11VA;
        case HwDecPreference::Auto:
#if defined(_WIN32)
            return AV_HWDEVICE_TYPE_D3D11VA;
#elif defined(__APPLE__)
            return AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
#else
            return AV_HWDEVICE_TYPE_VAAPI;
#endif
    }
    return AV_HWDEVICE_TYPE_NONE;
}

[[nodiscard]] const AVCodec* find_hw_compatible_decoder(
    AVCodecID codec_id,
    AVHWDeviceType hw_type,
    AVPixelFormat& hw_pix_fmt_out) noexcept {
    hw_pix_fmt_out = AV_PIX_FMT_NONE;
    if (hw_type == AV_HWDEVICE_TYPE_NONE) {
        return nullptr;
    }
    void* iter = nullptr;
    while (const AVCodec* codec = av_codec_iterate(&iter)) {
        if (codec->id != codec_id || !av_codec_is_decoder(codec)) {
            continue;
        }
        for (int i = 0;; ++i) {
            const AVCodecHWConfig* cfg = avcodec_get_hw_config(codec, i);
            if (!cfg) {
                break;
            }
            if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0 &&
                cfg->device_type == hw_type) {
                hw_pix_fmt_out = cfg->pix_fmt;
                return codec;
            }
        }
    }
    return nullptr;
}

[[nodiscard]] AVPixelFormat select_hw_format_cb(
    AVCodecContext* ctx,
    const AVPixelFormat* pix_fmts) noexcept {
    const auto expected = static_cast<AVPixelFormat>(reinterpret_cast<std::intptr_t>(ctx->opaque));
    for (const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == expected) {
            return *p;
        }
    }
    return avcodec_default_get_format(ctx, pix_fmts);
}

[[nodiscard]] bool is_valid_opus_head(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 19U) {
        return false;
    }
    static constexpr std::array<std::uint8_t, 8> kMagic = {
        0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64};
    for (std::size_t i = 0; i < kMagic.size(); ++i) {
        if (std::to_integer<std::uint8_t>(bytes[i]) != kMagic[i]) {
            return false;
        }
    }
    const auto channels = std::to_integer<std::uint8_t>(bytes[9]);
    return channels == 1U || channels == 2U;
}

} // namespace

std::string_view to_string(HwDecPreference pref) noexcept {
    switch (pref) {
        case HwDecPreference::Auto:
            return "auto";
        case HwDecPreference::Vaapi:
            return "vaapi";
        case HwDecPreference::D3d11va:
            return "d3d11va";
        case HwDecPreference::Software:
            return "software";
    }
    return "auto";
}

bool parse_hwdec_preference(std::string_view text, HwDecPreference& out) noexcept {
    if (text == "auto") {
        out = HwDecPreference::Auto;
        return true;
    }
    if (text == "vaapi") {
        out = HwDecPreference::Vaapi;
        return true;
    }
    if (text == "d3d11va") {
        out = HwDecPreference::D3d11va;
        return true;
    }
    if (text == "software" || text == "sw" || text == "none") {
        out = HwDecPreference::Software;
        return true;
    }
    return false;
}

std::string av_error_string(int errnum) {
    std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
    if (av_strerror(errnum, buf.data(), buf.size()) == 0) {
        return std::string(buf.data());
    }
    return "FFmpeg error " + std::to_string(errnum);
}

HwDecProbeResult probe_platform_hwdec() {
    const AVHWDeviceType hw_type = preferred_hw_device_type(HwDecPreference::Auto);
    if (hw_type == AV_HWDEVICE_TYPE_NONE) {
        return HwDecProbeResult{
            .available = false,
            .backend = "software",
            .detail = "No platform hardware decoder configured",
        };
    }

    const char* name = av_hwdevice_get_type_name(hw_type);
    const std::string backend_name = name ? name : "hw";

    AVBufferRef* raw_dev = nullptr;
    const int ret = av_hwdevice_ctx_create(&raw_dev, hw_type, nullptr, nullptr, 0);
    AvBufferRefPtr dev(raw_dev);
    if (ret < 0 || !dev) {
#if defined(__linux__)
        return HwDecProbeResult{
            .available = false,
            .backend = backend_name,
            .detail = "VA-API unavailable (" + av_error_string(ret) +
                      "); native viewer falls back to CPU decode. On Intel Linux install intel-media-driver; on AMD ensure mesa VA-API is installed",
        };
#else
        return HwDecProbeResult{
            .available = false,
            .backend = backend_name,
            .detail = backend_name + " unavailable (" + av_error_string(ret) + "); native viewer will use software fallback",
        };
#endif
    }

    return HwDecProbeResult{
        .available = true,
        .backend = backend_name,
        .detail = backend_name + " hardware video decode ready",
    };
}

NativeVideoDecoder::NativeVideoDecoder(HwDecPreference pref)
    : preference_(pref),
      raw_frame_(av_frame_alloc()),
      packet_(av_packet_alloc()) {}

bool NativeVideoDecoder::open(
    protocol::CodecId codec,
    std::uint32_t width,
    std::uint32_t height,
    std::string& error_out) {
    close();
    codec_ = codec;
    configured_width_ = width;
    configured_height_ = height;

    const bool try_hw = preference_ != HwDecPreference::Software &&
                        !(preference_ == HwDecPreference::Auto && hw_device_unavailable_);
    if (try_hw && open_internal(true, error_out)) {
        return true;
    }

    if (preference_ == HwDecPreference::Auto) {
        error_out.clear();
        return open_internal(false, error_out);
    }

    if (!try_hw) {
        return open_internal(false, error_out);
    }

    return false;
}

void NativeVideoDecoder::close() noexcept {
    codec_ctx_.reset();
    hw_device_ctx_.reset();
    active_hw_type_ = AV_HWDEVICE_TYPE_NONE;
    expected_hw_pix_fmt_ = AV_PIX_FMT_NONE;
    active_backend_ = "none";
    decoded_any_frame_ = false;
}

bool NativeVideoDecoder::open_internal(bool allow_hw, std::string& error_out) {
    codec_ctx_.reset();
    hw_device_ctx_.reset();
    active_hw_type_ = AV_HWDEVICE_TYPE_NONE;
    expected_hw_pix_fmt_ = AV_PIX_FMT_NONE;
    decoded_any_frame_ = false;

    const AVCodecID av_codec_id = to_av_codec_id(codec_);
    if (av_codec_id == AV_CODEC_ID_NONE) {
        error_out = "Unsupported video codec";
        return false;
    }

    const AVCodec* decoder = nullptr;
    if (allow_hw) {
        const AVHWDeviceType desired_hw = preferred_hw_device_type(preference_);
        AVPixelFormat hw_fmt = AV_PIX_FMT_NONE;
        const AVCodec* hw_codec = find_hw_compatible_decoder(av_codec_id, desired_hw, hw_fmt);
        if (hw_codec && desired_hw != AV_HWDEVICE_TYPE_NONE) {
            AVBufferRef* raw_hw = nullptr;
            const int hw_ret = av_hwdevice_ctx_create(&raw_hw, desired_hw, nullptr, nullptr, 0);
            if (hw_ret >= 0 && raw_hw) {
                hw_device_ctx_.reset(raw_hw);
                active_hw_type_ = desired_hw;
                expected_hw_pix_fmt_ = hw_fmt;
                decoder = hw_codec;
            } else if (preference_ != HwDecPreference::Auto) {
                error_out = "Failed to initialize hardware decoder: " + av_error_string(hw_ret);
                return false;
            } else {
                // Remember unavailable host HW device so rotation reopens do not re-probe VA-API every time.
                hw_device_unavailable_ = true;
            }
        } else if (preference_ != HwDecPreference::Auto) {
            error_out = "Requested hardware decoder not supported for this codec";
            return false;
        }
    }

    if (!decoder) {
        decoder = avcodec_find_decoder(av_codec_id);
        if (!decoder) {
            error_out = "FFmpeg decoder not found for codec";
            return false;
        }
    }

    AvCodecContextPtr ctx(avcodec_alloc_context3(decoder));
    if (!ctx) {
        error_out = "Failed to allocate AVCodecContext";
        return false;
    }

    ctx->width = static_cast<int>(configured_width_);
    ctx->height = static_cast<int>(configured_height_);
    ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;

    if (hw_device_ctx_) {
        ctx->hw_device_ctx = av_buffer_ref(hw_device_ctx_.get());
        if (!ctx->hw_device_ctx) {
            error_out = "Failed to reference hardware device context";
            return false;
        }
        ctx->thread_count = 1;
        ctx->opaque = reinterpret_cast<void*>(static_cast<std::intptr_t>(expected_hw_pix_fmt_));
        ctx->get_format = select_hw_format_cb;
        if (av_codec_id == AV_CODEC_ID_H264) {
            // Allow Main/High HW decoders to decode Constrained/Plain Baseline profiles cleanly.
            ctx->hwaccel_flags |= AV_HWACCEL_FLAG_ALLOW_PROFILE_MISMATCH;
        }
        const char* hw_name = av_hwdevice_get_type_name(active_hw_type_);
        active_backend_ = hw_name ? hw_name : "hw";
    } else {
        // Software fallback: slice threading preserves 1-frame low-latency without frame-queue lag.
        const unsigned hw_threads = std::max(1U, std::thread::hardware_concurrency());
        ctx->thread_type = FF_THREAD_SLICE;
        ctx->thread_count = static_cast<int>(std::clamp(hw_threads, 1U, 4U));
        active_backend_ = "software";
    }

    const int open_ret = avcodec_open2(ctx.get(), decoder, nullptr);
    if (open_ret < 0) {
        error_out = "avcodec_open2 failed: " + av_error_string(open_ret);
        hw_device_ctx_.reset();
        active_hw_type_ = AV_HWDEVICE_TYPE_NONE;
        active_backend_ = "none";
        return false;
    }

    if (!raw_frame_) {
        raw_frame_.reset(av_frame_alloc());
    }
    if (!packet_) {
        packet_.reset(av_packet_alloc());
    }
    if (!raw_frame_ || !packet_) {
        error_out = "Failed to allocate FFmpeg frame/packet";
        return false;
    }

    codec_ctx_ = std::move(ctx);
    return true;
}

bool NativeVideoDecoder::materialize_frame(
    const AVFrame* src,
    DecodedVideoFrame& out,
    std::string& error_out) {
    AvFramePtr dst(av_frame_alloc());
    if (!dst) {
        error_out = "Failed to allocate output AVFrame";
        return false;
    }

    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(src->format));
    const bool is_hw_surface = (desc != nullptr) && ((desc->flags & AV_PIX_FMT_FLAG_HWACCEL) != 0);

    if (is_hw_surface) {
        dst->format = AV_PIX_FMT_NV12;
        int ret = av_hwframe_transfer_data(dst.get(), src, 0);
        if (ret < 0) {
            // Retry letting FFmpeg pick the preferred SW transfer format.
            av_frame_unref(dst.get());
            ret = av_hwframe_transfer_data(dst.get(), src, 0);
            if (ret < 0) {
                error_out = "av_hwframe_transfer_data failed: " + av_error_string(ret);
                return false;
            }
        }
        (void)av_frame_copy_props(dst.get(), src);
    } else {
        const int ret = av_frame_ref(dst.get(), src);
        if (ret < 0) {
            error_out = "av_frame_ref failed: " + av_error_string(ret);
            return false;
        }
    }

    AVPixelFormat fmt = static_cast<AVPixelFormat>(dst->format);
    if (fmt == AV_PIX_FMT_YUVJ420P) {
        fmt = AV_PIX_FMT_YUV420P;
    }

    out.width = dst->width;
    out.height = dst->height;
    out.format = fmt;
    out.colorspace = dst->colorspace;
    out.color_range = dst->color_range;
    out.pts_us = dst->pts;
    out.frame = std::move(dst);
    return true;
}

bool NativeVideoDecoder::decode_into(
    std::span<const std::byte> data,
    std::int64_t pts_us,
    bool is_keyframe,
    std::vector<DecodedVideoFrame>& out_frames,
    std::string& error_out) {
    if (!codec_ctx_ || !raw_frame_ || !packet_) {
        error_out = "Video decoder is not open";
        return false;
    }
    if (data.empty()) {
        return true;
    }

    av_packet_unref(packet_.get());
    const int alloc_ret = av_new_packet(packet_.get(), static_cast<int>(data.size()));
    if (alloc_ret < 0) {
        error_out = "av_new_packet failed: " + av_error_string(alloc_ret);
        return false;
    }
    std::memcpy(packet_->data, data.data(), data.size());
    packet_->pts = pts_us;
    packet_->dts = pts_us;
    if (is_keyframe) {
        packet_->flags |= AV_PKT_FLAG_KEY;
    }

    int send_ret = avcodec_send_packet(codec_ctx_.get(), packet_.get());
    if (send_ret < 0 && send_ret != AVERROR(EAGAIN)) {
        const bool can_fallback =
            hw_device_ctx_ != nullptr && preference_ == HwDecPreference::Auto && !decoded_any_frame_;
        if (can_fallback && open_internal(false, error_out)) {
            send_ret = avcodec_send_packet(codec_ctx_.get(), packet_.get());
        }
    }
    av_packet_unref(packet_.get());

    if (send_ret < 0 && send_ret != AVERROR(EAGAIN)) {
        error_out = "avcodec_send_packet failed: " + av_error_string(send_ret);
        return false;
    }

    for (;;) {
        const int recv_ret = avcodec_receive_frame(codec_ctx_.get(), raw_frame_.get());
        if (recv_ret == AVERROR(EAGAIN) || recv_ret == AVERROR_EOF) {
            break;
        }
        if (recv_ret < 0) {
            error_out = "avcodec_receive_frame failed: " + av_error_string(recv_ret);
            return false;
        }

        decoded_any_frame_ = true;
        DecodedVideoFrame out;
        const bool ok = materialize_frame(raw_frame_.get(), out, error_out);
        av_frame_unref(raw_frame_.get());
        if (!ok) {
            return false;
        }
        out_frames.push_back(std::move(out));
    }

    return true;
}

bool NativeAudioDecoder::open(
    protocol::CodecId codec,
    std::span<const std::byte> extradata,
    std::string& error_out) {
    close();
    codec_ = codec;

    const AVCodecID av_codec_id = to_av_codec_id(codec);
    if (av_codec_id == AV_CODEC_ID_NONE) {
        error_out = "Unsupported audio codec";
        return false;
    }

    const AVCodec* decoder = avcodec_find_decoder(av_codec_id);
    if (!decoder) {
        error_out = "FFmpeg audio decoder not found";
        return false;
    }

    AvCodecContextPtr ctx(avcodec_alloc_context3(decoder));
    if (!ctx) {
        error_out = "Failed to allocate audio AVCodecContext";
        return false;
    }

    ctx->sample_rate = kOutputSampleRate;
    ctx->pkt_timebase = AVRational{1, 1000000};
    int channels = kOutputChannels;
    if (codec == protocol::CodecId::Opus && is_valid_opus_head(extradata)) {
        channels = static_cast<int>(std::to_integer<std::uint8_t>(extradata[9]));
        auto* extra = static_cast<std::uint8_t*>(
            av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!extra) {
            error_out = "Failed to allocate Opus extradata";
            return false;
        }
        std::memcpy(extra, extradata.data(), extradata.size());
        ctx->extradata = extra;
        ctx->extradata_size = static_cast<int>(extradata.size());
    } else if (codec != protocol::CodecId::Opus && !extradata.empty()) {
        auto* extra = static_cast<std::uint8_t*>(
            av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!extra) {
            error_out = "Failed to allocate audio extradata";
            return false;
        }
        std::memcpy(extra, extradata.data(), extradata.size());
        ctx->extradata = extra;
        ctx->extradata_size = static_cast<int>(extradata.size());
    }

    av_channel_layout_default(&ctx->ch_layout, channels);

    const int ret = avcodec_open2(ctx.get(), decoder, nullptr);
    if (ret < 0) {
        error_out = "Failed to open audio codec: " + av_error_string(ret);
        return false;
    }

    frame_.reset(av_frame_alloc());
    packet_.reset(av_packet_alloc());
    if (!frame_ || !packet_) {
        error_out = "Failed to allocate audio frame/packet";
        return false;
    }

    codec_ctx_ = std::move(ctx);
    return true;
}

void NativeAudioDecoder::close() noexcept {
    swr_.reset();
    swr_in_rate_ = 0;
    swr_in_channels_ = 0;
    swr_in_fmt_ = AV_SAMPLE_FMT_NONE;
    codec_ctx_.reset();
    frame_.reset();
    packet_.reset();
}

bool NativeAudioDecoder::ensure_resampler(const AVFrame* frame, std::string& error_out) {
    const int in_rate = frame->sample_rate > 0 ? frame->sample_rate : kOutputSampleRate;
    const int in_channels = frame->ch_layout.nb_channels > 0 ? frame->ch_layout.nb_channels : kOutputChannels;
    const auto in_fmt = static_cast<AVSampleFormat>(frame->format);

    if (swr_ && swr_in_rate_ == in_rate && swr_in_channels_ == in_channels && swr_in_fmt_ == in_fmt) {
        return true;
    }

    AVChannelLayout out_layout{};
    av_channel_layout_default(&out_layout, kOutputChannels);

    AVChannelLayout in_layout{};
    if (frame->ch_layout.nb_channels > 0) {
        (void)av_channel_layout_copy(&in_layout, &frame->ch_layout);
    } else {
        av_channel_layout_default(&in_layout, in_channels);
    }

    SwrContext* raw_swr = nullptr;
    int ret = swr_alloc_set_opts2(
        &raw_swr,
        &out_layout,
        AV_SAMPLE_FMT_FLT,
        kOutputSampleRate,
        &in_layout,
        in_fmt,
        in_rate,
        0,
        nullptr);
    av_channel_layout_uninit(&out_layout);
    av_channel_layout_uninit(&in_layout);

    if (ret < 0 || !raw_swr) {
        error_out = "swr_alloc_set_opts2 failed: " + av_error_string(ret);
        return false;
    }

    SwrContextPtr swr(raw_swr);
    ret = swr_init(swr.get());
    if (ret < 0) {
        error_out = "swr_init failed: " + av_error_string(ret);
        return false;
    }

    swr_ = std::move(swr);
    swr_in_rate_ = in_rate;
    swr_in_channels_ = in_channels;
    swr_in_fmt_ = in_fmt;
    return true;
}

bool NativeAudioDecoder::decode(
    std::span<const std::byte> payload,
    std::int64_t pts_us,
    std::vector<float>& pcm_interleaved_out,
    bool& has_signal_out,
    std::string& error_out) {
    pcm_interleaved_out.clear();
    has_signal_out = false;

    if (!codec_ctx_ || !frame_ || !packet_) {
        error_out = "Audio decoder is not open";
        return false;
    }
    if (payload.empty()) {
        return true;
    }

    av_packet_unref(packet_.get());
    const int alloc_ret = av_new_packet(packet_.get(), static_cast<int>(payload.size()));
    if (alloc_ret < 0) {
        error_out = "audio av_new_packet failed: " + av_error_string(alloc_ret);
        return false;
    }
    std::memcpy(packet_->data, payload.data(), payload.size());
    packet_->pts = pts_us;
    packet_->dts = pts_us;

    const int send_ret = avcodec_send_packet(codec_ctx_.get(), packet_.get());
    av_packet_unref(packet_.get());
    if (send_ret < 0 && send_ret != AVERROR(EAGAIN)) {
        error_out = "audio avcodec_send_packet failed: " + av_error_string(send_ret);
        return false;
    }

    for (;;) {
        const int recv_ret = avcodec_receive_frame(codec_ctx_.get(), frame_.get());
        if (recv_ret == AVERROR(EAGAIN) || recv_ret == AVERROR_EOF) {
            break;
        }
        if (recv_ret < 0) {
            error_out = "audio avcodec_receive_frame failed: " + av_error_string(recv_ret);
            return false;
        }

        if (!ensure_resampler(frame_.get(), error_out)) {
            av_frame_unref(frame_.get());
            return false;
        }

        const int max_out_samples = swr_get_out_samples(swr_.get(), frame_->nb_samples) + 32;
        const std::size_t old_floats = pcm_interleaved_out.size();
        pcm_interleaved_out.resize(old_floats + static_cast<std::size_t>(max_out_samples) * kOutputChannels);

        auto* dst_ptr = reinterpret_cast<std::uint8_t*>(pcm_interleaved_out.data() + old_floats);
        const int converted = swr_convert(
            swr_.get(),
            &dst_ptr,
            max_out_samples,
            const_cast<const std::uint8_t**>(frame_->extended_data),
            frame_->nb_samples);
        av_frame_unref(frame_.get());

        if (converted < 0) {
            pcm_interleaved_out.resize(old_floats);
            error_out = "swr_convert failed: " + av_error_string(converted);
            return false;
        }

        pcm_interleaved_out.resize(old_floats + static_cast<std::size_t>(converted) * kOutputChannels);
    }

    for (std::size_t i = 0; i < pcm_interleaved_out.size(); i += 8U) {
        if (std::fabs(pcm_interleaved_out[i]) > 0.002f) {
            has_signal_out = true;
            break;
        }
    }

    return true;
}

} // namespace works::dreamteam::xiascreen::native
