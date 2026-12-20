#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace works::dreamteam::xiascreen::protocol {

inline constexpr std::size_t kDeviceMetaLength = 64;
inline constexpr std::size_t kCodecHeaderLength = 4;
inline constexpr std::size_t kPacketHeaderLength = 12;
inline constexpr std::uint32_t kMaxMediaPayloadBytes = 32U * 1024U * 1024U; // 32 MiB sanity cap

inline constexpr std::uint64_t kPacketFlagSession = 1ULL << 63;
inline constexpr std::uint64_t kPacketFlagConfig = 1ULL << 62;
inline constexpr std::uint64_t kPacketFlagKeyFrame = 1ULL << 61;
inline constexpr std::uint64_t kPacketPtsMask = (1ULL << 61) - 1ULL;

enum class CodecId : std::uint32_t {
    Disabled = 0x00000000U,
    ConfigError = 0x00000001U,
    H264 = 0x68323634U, // "h264"
    H265 = 0x68323635U, // "h265"
    Av1 = 0x00617631U,  // "\0av1"
    Opus = 0x6F707573U, // "opus"
    Aac = 0x00616163U,  // "\0aac"
    Flac = 0x666C6163U, // "flac"
    Raw = 0x00726177U,  // "\0raw"
};

enum class StreamKind : std::uint8_t {
    Video = 1,
    Audio = 2,
};

struct SessionMeta {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool client_resized = false;
};

struct MediaPacketHeader {
    std::uint64_t pts_us = 0;
    std::uint32_t payload_size = 0;
    bool is_config = false;
    bool is_keyframe = false;
};

using PacketHeader = std::variant<SessionMeta, MediaPacketHeader>;

[[nodiscard]] std::uint16_t read_be16(std::span<const std::byte, 2> bytes) noexcept;
[[nodiscard]] std::uint32_t read_be32(std::span<const std::byte, 4> bytes) noexcept;
[[nodiscard]] std::uint64_t read_be64(std::span<const std::byte, 8> bytes) noexcept;

void write_be16(std::span<std::byte, 2> out, std::uint16_t value) noexcept;
void write_be32(std::span<std::byte, 4> out, std::uint32_t value) noexcept;
void write_be64(std::span<std::byte, 8> out, std::uint64_t value) noexcept;

[[nodiscard]] std::string_view codec_name(CodecId codec) noexcept;
[[nodiscard]] bool is_video_codec(CodecId codec) noexcept;
[[nodiscard]] bool is_audio_codec(CodecId codec) noexcept;

[[nodiscard]] PacketHeader parse_packet_header(std::span<const std::byte, kPacketHeaderLength> header) noexcept;

struct DemuxCallbacks {
    std::function<void(std::string_view device_name)> on_device_meta;
    std::function<void(CodecId codec)> on_codec_header;
    std::function<void(const SessionMeta& session)> on_session_meta;
    std::function<void(const MediaPacketHeader& header, std::span<const std::byte> payload)> on_media_packet;
    std::function<void(std::string_view reason)> on_error;
};

class ScrcpyStreamDemuxer {
public:
    ScrcpyStreamDemuxer(StreamKind kind, bool expect_device_meta, DemuxCallbacks callbacks);

    // Feeds arbitrary TCP chunk bytes; returns false if the stream entered an error/disabled state.
    [[nodiscard]] bool feed(std::span<const std::byte> chunk);

    [[nodiscard]] bool failed() const noexcept { return state_ == State::Failed; }
    [[nodiscard]] bool stream_disabled() const noexcept { return state_ == State::Disabled; }
    [[nodiscard]] std::optional<CodecId> codec() const noexcept { return codec_; }
    [[nodiscard]] const std::string& device_name() const noexcept { return device_name_; }

private:
    enum class State {
        DeviceMeta,
        CodecHeader,
        PacketHeader,
        MediaPayload,
        Disabled,
        Failed,
    };

    void fail(std::string_view reason);

    StreamKind kind_;
    DemuxCallbacks callbacks_;
    State state_;
    std::optional<CodecId> codec_;
    std::string device_name_;

    std::array<std::byte, kDeviceMetaLength> fixed_buf_{};
    std::size_t fixed_filled_ = 0;

    MediaPacketHeader current_packet_{};
    std::vector<std::byte> payload_buf_;
    std::size_t payload_filled_ = 0;
};

} // namespace works::dreamteam::xiascreen::protocol
