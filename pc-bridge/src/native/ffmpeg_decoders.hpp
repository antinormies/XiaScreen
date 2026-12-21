#pragma once

#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libswresample/swresample.h>
}

namespace works::dreamteam::xiascreen::native {

enum class HwDecPreference : std::uint8_t {
    Auto = 0,
    Vaapi,
    D3d11va,
    Software,
};

[[nodiscard]] std::string_view to_string(HwDecPreference pref) noexcept;
[[nodiscard]] bool parse_hwdec_preference(std::string_view text, HwDecPreference& out) noexcept;

struct AvCodecContextDeleter {
    void operator()(AVCodecContext* ctx) const noexcept {
        if (ctx) {
            avcodec_free_context(&ctx);
        }
    }
};

struct AvFrameDeleter {
    void operator()(AVFrame* frame) const noexcept {
        if (frame) {
            av_frame_free(&frame);
        }
    }
};

struct AvPacketDeleter {
    void operator()(AVPacket* pkt) const noexcept {
        if (pkt) {
            av_packet_free(&pkt);
        }
    }
};

struct AvBufferRefDeleter {
    void operator()(AVBufferRef* ref) const noexcept {
        if (ref) {
            av_buffer_unref(&ref);
        }
    }
};

struct SwrContextDeleter {
    void operator()(SwrContext* swr) const noexcept {
        if (swr) {
            swr_free(&swr);
        }
    }
};

using AvCodecContextPtr = std::unique_ptr<AVCodecContext, AvCodecContextDeleter>;
using AvFramePtr = std::unique_ptr<AVFrame, AvFrameDeleter>;
using AvPacketPtr = std::unique_ptr<AVPacket, AvPacketDeleter>;
using AvBufferRefPtr = std::unique_ptr<AVBufferRef, AvBufferRefDeleter>;
using SwrContextPtr = std::unique_ptr<SwrContext, SwrContextDeleter>;

[[nodiscard]] std::string av_error_string(int errnum);

// Checks whether a platform hardware video decode device can be initialized right now.
struct HwDecProbeResult {
    bool available = false;
    std::string backend;
    std::string detail;
};
[[nodiscard]] HwDecProbeResult probe_platform_hwdec();

// Decoded display-ready frame in CPU-accessible YUV420P or NV12 layout for SDL3 GPU upload.
struct DecodedVideoFrame {
    AvFramePtr frame;
    int width = 0;
    int height = 0;
    AVPixelFormat format = AV_PIX_FMT_NONE;
    AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
    AVColorRange color_range = AVCOL_RANGE_UNSPECIFIED;
    std::int64_t pts_us = 0;
};

// Low-latency RAII FFmpeg video decoder with automatic HW->SW fallback.
class NativeVideoDecoder {
public:
    explicit NativeVideoDecoder(HwDecPreference pref = HwDecPreference::Auto);

    [[nodiscard]] bool open(
        protocol::CodecId codec,
        std::uint32_t width,
        std::uint32_t height,
        std::string& error_out);

    void close() noexcept;

    // Decodes one complete Annex-B / access-unit packet; invokes `on_frame` for each output frame.
    // Returns false only on unrecoverable decode error.
    template <typename Callback>
    [[nodiscard]] bool decode(
        std::span<const std::byte> data,
        std::int64_t pts_us,
        bool is_keyframe,
        Callback&& on_frame,
        std::string& error_out) {
        std::vector<DecodedVideoFrame> frames;
        if (!decode_into(data, pts_us, is_keyframe, frames, error_out)) {
            return false;
        }
        for (auto& f : frames) {
            on_frame(std::move(f));
        }
        return true;
    }

    [[nodiscard]] bool decode_into(
        std::span<const std::byte> data,
        std::int64_t pts_us,
        bool is_keyframe,
        std::vector<DecodedVideoFrame>& out_frames,
        std::string& error_out);

    [[nodiscard]] bool is_open() const noexcept { return codec_ctx_ != nullptr; }
    [[nodiscard]] std::string_view active_backend() const noexcept { return active_backend_; }
    [[nodiscard]] protocol::CodecId codec() const noexcept { return codec_; }

private:
    [[nodiscard]] bool open_internal(bool allow_hw, std::string& error_out);
    [[nodiscard]] bool materialize_frame(const AVFrame* src, DecodedVideoFrame& out, std::string& error_out);

    HwDecPreference preference_ = HwDecPreference::Auto;
    protocol::CodecId codec_ = protocol::CodecId::Disabled;
    std::uint32_t configured_width_ = 0;
    std::uint32_t configured_height_ = 0;

    AvBufferRefPtr hw_device_ctx_;
    AVHWDeviceType active_hw_type_ = AV_HWDEVICE_TYPE_NONE;
    AVPixelFormat expected_hw_pix_fmt_ = AV_PIX_FMT_NONE;
    AvCodecContextPtr codec_ctx_;
    AvFramePtr raw_frame_;
    AvPacketPtr packet_;

    std::string active_backend_{"none"};
    bool decoded_any_frame_ = false;
    bool hw_device_unavailable_ = false;
};

// Low-latency RAII FFmpeg Opus/AAC audio decoder resampling to interleaved 48 kHz stereo float PCM.
class NativeAudioDecoder {
public:
    static constexpr int kOutputSampleRate = 48000;
    static constexpr int kOutputChannels = 2;

    [[nodiscard]] bool open(
        protocol::CodecId codec,
        std::span<const std::byte> extradata,
        std::string& error_out);

    void close() noexcept;

    [[nodiscard]] bool decode(
        std::span<const std::byte> payload,
        std::int64_t pts_us,
        std::vector<float>& pcm_interleaved_out,
        bool& has_signal_out,
        std::string& error_out);

    [[nodiscard]] bool is_open() const noexcept { return codec_ctx_ != nullptr; }

private:
    [[nodiscard]] bool ensure_resampler(const AVFrame* frame, std::string& error_out);

    protocol::CodecId codec_ = protocol::CodecId::Disabled;
    AvCodecContextPtr codec_ctx_;
    AvFramePtr frame_;
    AvPacketPtr packet_;
    SwrContextPtr swr_;

    int swr_in_rate_ = 0;
    int swr_in_channels_ = 0;
    AVSampleFormat swr_in_fmt_ = AV_SAMPLE_FMT_NONE;
};

} // namespace works::dreamteam::xiascreen::native
