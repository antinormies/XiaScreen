#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace works::dreamteam::xiascreen::protocol {

namespace {

[[nodiscard]] constexpr std::uint8_t u8(std::byte b) noexcept {
    return std::to_integer<std::uint8_t>(b);
}

} // namespace

std::uint16_t read_be16(std::span<const std::byte, 2> bytes) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(u8(bytes[0])) << 8U) |
                                      static_cast<std::uint16_t>(u8(bytes[1])));
}

std::uint32_t read_be32(std::span<const std::byte, 4> bytes) noexcept {
    return (static_cast<std::uint32_t>(u8(bytes[0])) << 24U) |
           (static_cast<std::uint32_t>(u8(bytes[1])) << 16U) |
           (static_cast<std::uint32_t>(u8(bytes[2])) << 8U) |
           static_cast<std::uint32_t>(u8(bytes[3]));
}

std::uint64_t read_be64(std::span<const std::byte, 8> bytes) noexcept {
    return (static_cast<std::uint64_t>(u8(bytes[0])) << 56U) |
           (static_cast<std::uint64_t>(u8(bytes[1])) << 48U) |
           (static_cast<std::uint64_t>(u8(bytes[2])) << 40U) |
           (static_cast<std::uint64_t>(u8(bytes[3])) << 32U) |
           (static_cast<std::uint64_t>(u8(bytes[4])) << 24U) |
           (static_cast<std::uint64_t>(u8(bytes[5])) << 16U) |
           (static_cast<std::uint64_t>(u8(bytes[6])) << 8U) |
           static_cast<std::uint64_t>(u8(bytes[7]));
}

void write_be16(std::span<std::byte, 2> out, std::uint16_t value) noexcept {
    out[0] = static_cast<std::byte>((value >> 8U) & 0xFFU);
    out[1] = static_cast<std::byte>(value & 0xFFU);
}

void write_be32(std::span<std::byte, 4> out, std::uint32_t value) noexcept {
    out[0] = static_cast<std::byte>((value >> 24U) & 0xFFU);
    out[1] = static_cast<std::byte>((value >> 16U) & 0xFFU);
    out[2] = static_cast<std::byte>((value >> 8U) & 0xFFU);
    out[3] = static_cast<std::byte>(value & 0xFFU);
}

void write_be64(std::span<std::byte, 8> out, std::uint64_t value) noexcept {
    out[0] = static_cast<std::byte>((value >> 56U) & 0xFFU);
    out[1] = static_cast<std::byte>((value >> 48U) & 0xFFU);
    out[2] = static_cast<std::byte>((value >> 40U) & 0xFFU);
    out[3] = static_cast<std::byte>((value >> 32U) & 0xFFU);
    out[4] = static_cast<std::byte>((value >> 24U) & 0xFFU);
    out[5] = static_cast<std::byte>((value >> 16U) & 0xFFU);
    out[6] = static_cast<std::byte>((value >> 8U) & 0xFFU);
    out[7] = static_cast<std::byte>(value & 0xFFU);
}

std::string_view codec_name(CodecId codec) noexcept {
    switch (codec) {
        case CodecId::Disabled:
            return "disabled";
        case CodecId::ConfigError:
            return "config_error";
        case CodecId::H264:
            return "h264";
        case CodecId::H265:
            return "h265";
        case CodecId::Av1:
            return "av1";
        case CodecId::Opus:
            return "opus";
        case CodecId::Aac:
            return "aac";
        case CodecId::Flac:
            return "flac";
        case CodecId::Raw:
            return "raw";
    }
    return "unknown";
}

bool is_video_codec(CodecId codec) noexcept {
    return codec == CodecId::H264 || codec == CodecId::H265 || codec == CodecId::Av1;
}

bool is_audio_codec(CodecId codec) noexcept {
    return codec == CodecId::Opus || codec == CodecId::Aac || codec == CodecId::Flac || codec == CodecId::Raw;
}

PacketHeader parse_packet_header(std::span<const std::byte, kPacketHeaderLength> header) noexcept {
    const std::uint64_t pts_and_flags = read_be64(header.subspan<0, 8>());
    if ((pts_and_flags & kPacketFlagSession) != 0ULL) {
        const std::uint32_t flags = read_be32(header.subspan<0, 4>());
        const std::uint32_t width = read_be32(header.subspan<4, 4>());
        const std::uint32_t height = read_be32(header.subspan<8, 4>());
        return SessionMeta{
            .width = width,
            .height = height,
            .client_resized = (flags & 1U) != 0U,
        };
    }

    const bool is_config = (pts_and_flags & kPacketFlagConfig) != 0ULL;
    const bool is_keyframe = !is_config && ((pts_and_flags & kPacketFlagKeyFrame) != 0ULL);
    const std::uint64_t pts_us = is_config ? 0ULL : (pts_and_flags & kPacketPtsMask);
    const std::uint32_t payload_size = read_be32(header.subspan<8, 4>());

    return MediaPacketHeader{
        .pts_us = pts_us,
        .payload_size = payload_size,
        .is_config = is_config,
        .is_keyframe = is_keyframe,
    };
}

ScrcpyStreamDemuxer::ScrcpyStreamDemuxer(StreamKind kind, bool expect_device_meta, DemuxCallbacks callbacks)
    : kind_(kind),
      callbacks_(std::move(callbacks)),
      state_(expect_device_meta ? State::DeviceMeta : State::CodecHeader) {}

void ScrcpyStreamDemuxer::fail(std::string_view reason) {
    state_ = State::Failed;
    if (callbacks_.on_error) {
        callbacks_.on_error(reason);
    }
}

bool ScrcpyStreamDemuxer::feed(std::span<const std::byte> chunk) {
    if (state_ == State::Failed || state_ == State::Disabled) {
        return false;
    }

    std::size_t offset = 0;
    while (offset < chunk.size()) {
        if (state_ == State::DeviceMeta) {
            const std::size_t need = kDeviceMetaLength - fixed_filled_;
            const std::size_t take = std::min(need, chunk.size() - offset);
            std::memcpy(fixed_buf_.data() + fixed_filled_, chunk.data() + offset, take);
            fixed_filled_ += take;
            offset += take;

            if (fixed_filled_ == kDeviceMetaLength) {
                std::size_t name_len = 0;
                while (name_len < kDeviceMetaLength && fixed_buf_[name_len] != std::byte{0}) {
                    ++name_len;
                }
                device_name_.assign(reinterpret_cast<const char*>(fixed_buf_.data()), name_len);
                fixed_filled_ = 0;
                state_ = State::CodecHeader;
                if (callbacks_.on_device_meta) {
                    callbacks_.on_device_meta(device_name_);
                }
            }
            continue;
        }

        if (state_ == State::CodecHeader) {
            const std::size_t need = kCodecHeaderLength - fixed_filled_;
            const std::size_t take = std::min(need, chunk.size() - offset);
            std::memcpy(fixed_buf_.data() + fixed_filled_, chunk.data() + offset, take);
            fixed_filled_ += take;
            offset += take;

            if (fixed_filled_ == kCodecHeaderLength) {
                const auto raw_codec = read_be32(std::span<const std::byte, 4>{fixed_buf_.data(), 4});
                const auto parsed_codec = static_cast<CodecId>(raw_codec);
                fixed_filled_ = 0;
                codec_ = parsed_codec;

                if (parsed_codec == CodecId::Disabled) {
                    state_ = State::Disabled;
                    if (callbacks_.on_codec_header) {
                        callbacks_.on_codec_header(parsed_codec);
                    }
                    return false;
                }
                if (parsed_codec == CodecId::ConfigError) {
                    fail("scrcpy-server reported codec configuration error");
                    return false;
                }
                if (kind_ == StreamKind::Video && !is_video_codec(parsed_codec)) {
                    fail("unexpected non-video codec id on video stream");
                    return false;
                }
                if (kind_ == StreamKind::Audio && !is_audio_codec(parsed_codec)) {
                    fail("unexpected non-audio codec id on audio stream");
                    return false;
                }

                state_ = State::PacketHeader;
                if (callbacks_.on_codec_header) {
                    callbacks_.on_codec_header(parsed_codec);
                }
            }
            continue;
        }

        if (state_ == State::PacketHeader) {
            const std::size_t need = kPacketHeaderLength - fixed_filled_;
            const std::size_t take = std::min(need, chunk.size() - offset);
            std::memcpy(fixed_buf_.data() + fixed_filled_, chunk.data() + offset, take);
            fixed_filled_ += take;
            offset += take;

            if (fixed_filled_ == kPacketHeaderLength) {
                const auto parsed = parse_packet_header(
                    std::span<const std::byte, kPacketHeaderLength>{fixed_buf_.data(), kPacketHeaderLength});
                fixed_filled_ = 0;

                if (const auto* session = std::get_if<SessionMeta>(&parsed)) {
                    if (kind_ != StreamKind::Video) {
                        fail("received session metadata header on non-video stream");
                        return false;
                    }
                    if (callbacks_.on_session_meta) {
                        callbacks_.on_session_meta(*session);
                    }
                    continue;
                }

                const auto& media = std::get<MediaPacketHeader>(parsed);
                if (media.payload_size > kMaxMediaPayloadBytes) {
                    fail("media packet payload exceeds 32 MiB safety limit");
                    return false;
                }

                current_packet_ = media;
                if (media.payload_size == 0) {
                    if (callbacks_.on_media_packet) {
                        callbacks_.on_media_packet(current_packet_, {});
                    }
                    continue;
                }

                // Zero-copy fast path: if the full payload already sits inside the caller's chunk,
                // deliver a direct span view without touching payload_buf_.
                if (chunk.size() - offset >= media.payload_size) {
                    const auto payload_view = chunk.subspan(offset, media.payload_size);
                    offset += media.payload_size;
                    if (callbacks_.on_media_packet) {
                        callbacks_.on_media_packet(current_packet_, payload_view);
                    }
                    continue;
                }

                payload_buf_.resize(media.payload_size);
                payload_filled_ = 0;
                state_ = State::MediaPayload;
            }
            continue;
        }

        if (state_ == State::MediaPayload) {
            const std::size_t need = payload_buf_.size() - payload_filled_;
            const std::size_t take = std::min(need, chunk.size() - offset);
            std::memcpy(payload_buf_.data() + payload_filled_, chunk.data() + offset, take);
            payload_filled_ += take;
            offset += take;

            if (payload_filled_ == payload_buf_.size()) {
                state_ = State::PacketHeader;
                payload_filled_ = 0;
                if (callbacks_.on_media_packet) {
                    callbacks_.on_media_packet(current_packet_, payload_buf_);
                }
            }
        }
    }

    return true;
}

} // namespace works::dreamteam::xiascreen::protocol
