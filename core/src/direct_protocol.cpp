#include "xiascreen/protocol/direct_protocol.hpp"

#include <algorithm>
#include <cstring>

namespace works::dreamteam::xiascreen::protocol {

namespace {

[[nodiscard]] std::vector<std::byte> build_frame(
    DirectFrameType type,
    std::uint16_t flags,
    std::size_t payload_size) {
    std::vector<std::byte> frame(kDirectFrameHeaderBytes + payload_size);
    frame[0] = static_cast<std::byte>(kDirectProtocolVersion);
    frame[1] = static_cast<std::byte>(type);
    write_be16(std::span<std::byte, 2>{frame.data() + 2, 2}, flags);
    write_be32(std::span<std::byte, 4>{frame.data() + 4, 4}, static_cast<std::uint32_t>(payload_size));
    return frame;
}

[[nodiscard]] bool is_valid_frame_type(std::uint8_t raw) noexcept {
    switch (static_cast<DirectFrameType>(raw)) {
        case DirectFrameType::ControlJson:
        case DirectFrameType::VideoConfig:
        case DirectFrameType::VideoPacket:
        case DirectFrameType::AudioConfig:
        case DirectFrameType::AudioPacket:
            return true;
    }
    return false;
}

} // namespace

std::vector<std::byte> encode_direct_control_json(std::string_view json) {
    auto frame = build_frame(DirectFrameType::ControlJson, 0U, json.size());
    if (!json.empty()) {
        std::memcpy(frame.data() + kDirectFrameHeaderBytes, json.data(), json.size());
    }
    return frame;
}

std::vector<std::byte> encode_direct_video_config(
    CodecId codec,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::byte> config_bytes) {
    constexpr std::size_t kMetaBytes = 12U;
    auto frame = build_frame(DirectFrameType::VideoConfig, 0U, kMetaBytes + config_bytes.size());
    write_be32(std::span<std::byte, 4>{frame.data() + kDirectFrameHeaderBytes + 0, 4}, static_cast<std::uint32_t>(codec));
    write_be32(std::span<std::byte, 4>{frame.data() + kDirectFrameHeaderBytes + 4, 4}, width);
    write_be32(std::span<std::byte, 4>{frame.data() + kDirectFrameHeaderBytes + 8, 4}, height);
    if (!config_bytes.empty()) {
        std::memcpy(frame.data() + kDirectFrameHeaderBytes + kMetaBytes, config_bytes.data(), config_bytes.size());
    }
    return frame;
}

std::vector<std::byte> encode_direct_video_packet(
    std::uint64_t pts_us,
    bool is_keyframe,
    std::span<const std::byte> payload) {
    constexpr std::size_t kPtsBytes = 8U;
    const std::uint16_t flags = is_keyframe ? kDirectFlagKeyFrame : 0U;
    auto frame = build_frame(DirectFrameType::VideoPacket, flags, kPtsBytes + payload.size());
    write_be64(std::span<std::byte, 8>{frame.data() + kDirectFrameHeaderBytes, 8}, pts_us);
    if (!payload.empty()) {
        std::memcpy(frame.data() + kDirectFrameHeaderBytes + kPtsBytes, payload.data(), payload.size());
    }
    return frame;
}

std::vector<std::byte> encode_direct_audio_config(
    CodecId codec,
    std::span<const std::byte> config_bytes) {
    constexpr std::size_t kCodecBytes = 4U;
    auto frame = build_frame(DirectFrameType::AudioConfig, 0U, kCodecBytes + config_bytes.size());
    write_be32(std::span<std::byte, 4>{frame.data() + kDirectFrameHeaderBytes, 4}, static_cast<std::uint32_t>(codec));
    if (!config_bytes.empty()) {
        std::memcpy(frame.data() + kDirectFrameHeaderBytes + kCodecBytes, config_bytes.data(), config_bytes.size());
    }
    return frame;
}

std::vector<std::byte> encode_direct_audio_packet(
    std::uint64_t pts_us,
    std::span<const std::byte> payload) {
    constexpr std::size_t kPtsBytes = 8U;
    auto frame = build_frame(DirectFrameType::AudioPacket, 0U, kPtsBytes + payload.size());
    write_be64(std::span<std::byte, 8>{frame.data() + kDirectFrameHeaderBytes, 8}, pts_us);
    if (!payload.empty()) {
        std::memcpy(frame.data() + kDirectFrameHeaderBytes + kPtsBytes, payload.data(), payload.size());
    }
    return frame;
}

DirectFrameDecoder::DirectFrameDecoder(DirectFrameCallbacks callbacks)
    : callbacks_(std::move(callbacks)) {}

bool DirectFrameDecoder::feed(std::span<const std::byte> chunk) {
    if (failed_) {
        return false;
    }

    std::size_t offset = 0;
    while (offset < chunk.size() && !failed_) {
        if (state_ == State::Header) {
            const std::size_t need = kDirectFrameHeaderBytes - header_filled_;
            const std::size_t take = std::min(need, chunk.size() - offset);
            std::memcpy(header_buf_.data() + header_filled_, chunk.data() + offset, take);
            header_filled_ += take;
            offset += take;

            if (header_filled_ < kDirectFrameHeaderBytes) {
                continue;
            }

            const std::uint8_t version = std::to_integer<std::uint8_t>(header_buf_[0]);
            const std::uint8_t raw_type = std::to_integer<std::uint8_t>(header_buf_[1]);
            if (version != kDirectProtocolVersion) {
                fail("Unsupported direct protocol version");
                return false;
            }
            if (!is_valid_frame_type(raw_type)) {
                fail("Unknown direct frame type");
                return false;
            }

            current_type_ = static_cast<DirectFrameType>(raw_type);
            current_flags_ = read_be16(std::span<const std::byte, 2>{header_buf_.data() + 2, 2});
            current_length_ = read_be32(std::span<const std::byte, 4>{header_buf_.data() + 4, 4});

            const std::uint32_t max_len = (current_type_ == DirectFrameType::ControlJson)
                                              ? kDirectMaxControlPayloadBytes
                                              : kDirectMaxMediaPayloadBytes;
            if (current_length_ > max_len) {
                fail("Direct frame payload exceeds size limit");
                return false;
            }

            header_filled_ = 0;
            payload_filled_ = 0;
            payload_buf_.resize(current_length_);
            if (current_length_ == 0U) {
                dispatch_frame();
            } else {
                state_ = State::Payload;
            }
        } else {
            const std::size_t need = current_length_ - payload_filled_;
            const std::size_t take = std::min(need, chunk.size() - offset);
            std::memcpy(payload_buf_.data() + payload_filled_, chunk.data() + offset, take);
            payload_filled_ += take;
            offset += take;

            if (payload_filled_ == current_length_) {
                state_ = State::Header;
                dispatch_frame();
            }
        }
    }

    return !failed_;
}

void DirectFrameDecoder::fail(std::string_view reason) {
    if (failed_) {
        return;
    }
    failed_ = true;
    if (callbacks_.on_error) {
        callbacks_.on_error(reason);
    }
}

void DirectFrameDecoder::dispatch_frame() {
    switch (current_type_) {
        case DirectFrameType::ControlJson: {
            if (callbacks_.on_control_json) {
                callbacks_.on_control_json(std::string_view(
                    reinterpret_cast<const char*>(payload_buf_.data()),
                    payload_buf_.size()));
            }
            break;
        }
        case DirectFrameType::VideoConfig: {
            if (payload_buf_.size() < 12U) {
                fail("Truncated video config frame");
                return;
            }
            DirectVideoConfig cfg;
            cfg.codec = static_cast<CodecId>(read_be32(std::span<const std::byte, 4>{payload_buf_.data() + 0, 4}));
            cfg.width = read_be32(std::span<const std::byte, 4>{payload_buf_.data() + 4, 4});
            cfg.height = read_be32(std::span<const std::byte, 4>{payload_buf_.data() + 8, 4});
            if (!is_video_codec(cfg.codec) || cfg.width == 0U || cfg.height == 0U ||
                cfg.width > 32768U || cfg.height > 32768U) {
                fail("Invalid video config metadata");
                return;
            }
            cfg.config_bytes.assign(payload_buf_.begin() + 12, payload_buf_.end());
            if (callbacks_.on_video_config) {
                callbacks_.on_video_config(cfg);
            }
            break;
        }
        case DirectFrameType::VideoPacket: {
            if (payload_buf_.size() < 8U) {
                fail("Truncated video packet frame");
                return;
            }
            const std::uint64_t pts_us = read_be64(std::span<const std::byte, 8>{payload_buf_.data(), 8});
            const bool is_keyframe = (current_flags_ & kDirectFlagKeyFrame) != 0U;
            if (callbacks_.on_video_packet) {
                callbacks_.on_video_packet(
                    pts_us,
                    is_keyframe,
                    std::span<const std::byte>{payload_buf_.data() + 8, payload_buf_.size() - 8});
            }
            break;
        }
        case DirectFrameType::AudioConfig: {
            if (payload_buf_.size() < 4U) {
                fail("Truncated audio config frame");
                return;
            }
            DirectAudioConfig cfg;
            cfg.codec = static_cast<CodecId>(read_be32(std::span<const std::byte, 4>{payload_buf_.data(), 4}));
            if (cfg.codec != CodecId::Disabled && !is_audio_codec(cfg.codec)) {
                fail("Invalid audio config codec");
                return;
            }
            cfg.config_bytes.assign(payload_buf_.begin() + 4, payload_buf_.end());
            if (callbacks_.on_audio_config) {
                callbacks_.on_audio_config(cfg);
            }
            break;
        }
        case DirectFrameType::AudioPacket: {
            if (payload_buf_.size() < 8U) {
                fail("Truncated audio packet frame");
                return;
            }
            const std::uint64_t pts_us = read_be64(std::span<const std::byte, 8>{payload_buf_.data(), 8});
            if (callbacks_.on_audio_packet) {
                callbacks_.on_audio_packet(
                    pts_us,
                    std::span<const std::byte>{payload_buf_.data() + 8, payload_buf_.size() - 8});
            }
            break;
        }
    }
}

} // namespace works::dreamteam::xiascreen::protocol
