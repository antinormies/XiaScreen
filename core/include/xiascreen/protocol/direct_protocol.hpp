#pragma once

#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::protocol {

// Authenticated direct stream framing carried over TLS 1.3 (Wi-Fi TCP, USB AOA, or verified USB net).
// Frame header (8 bytes, big-endian):
//   [0]    uint8  version (0x01)
//   [1]    uint8  type (DirectFrameType)
//   [2..3] uint16 flags
//   [4..7] uint32 payload_size
inline constexpr std::uint8_t kDirectProtocolVersion = 1U;
inline constexpr std::size_t kDirectFrameHeaderBytes = 8U;
inline constexpr std::uint32_t kDirectMaxControlPayloadBytes = 64U * 1024U;
inline constexpr std::uint32_t kDirectMaxMediaPayloadBytes = 16U * 1024U * 1024U;

inline constexpr std::uint16_t kDirectFlagKeyFrame = 1U << 0;

enum class DirectFrameType : std::uint8_t {
    ControlJson = 0x01,
    VideoConfig = 0x02,
    VideoPacket = 0x03,
    AudioConfig = 0x04,
    AudioPacket = 0x05,
};

struct DirectVideoConfig {
    CodecId codec = CodecId::Disabled;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::byte> config_bytes;
};

struct DirectAudioConfig {
    CodecId codec = CodecId::Disabled;
    std::vector<std::byte> config_bytes;
};

struct DirectFrameCallbacks {
    std::function<void(std::string_view json)> on_control_json{};
    std::function<void(const DirectVideoConfig& config)> on_video_config{};
    std::function<void(std::uint64_t pts_us, bool is_keyframe, std::span<const std::byte> payload)> on_video_packet{};
    std::function<void(const DirectAudioConfig& config)> on_audio_config{};
    std::function<void(std::uint64_t pts_us, std::span<const std::byte> payload)> on_audio_packet{};
    std::function<void(std::string_view reason)> on_error{};
};

[[nodiscard]] std::vector<std::byte> encode_direct_control_json(std::string_view json);
[[nodiscard]] std::vector<std::byte> encode_direct_video_config(
    CodecId codec,
    std::uint32_t width,
    std::uint32_t height,
    std::span<const std::byte> config_bytes);
[[nodiscard]] std::vector<std::byte> encode_direct_video_packet(
    std::uint64_t pts_us,
    bool is_keyframe,
    std::span<const std::byte> payload);
[[nodiscard]] std::vector<std::byte> encode_direct_audio_config(
    CodecId codec,
    std::span<const std::byte> config_bytes);
[[nodiscard]] std::vector<std::byte> encode_direct_audio_packet(
    std::uint64_t pts_us,
    std::span<const std::byte> payload);

class DirectFrameDecoder {
public:
    explicit DirectFrameDecoder(DirectFrameCallbacks callbacks);

    [[nodiscard]] bool feed(std::span<const std::byte> chunk);
    [[nodiscard]] bool failed() const noexcept { return failed_; }

private:
    enum class State : std::uint8_t {
        Header,
        Payload,
    };

    void fail(std::string_view reason);
    void dispatch_frame();

    DirectFrameCallbacks callbacks_;
    State state_ = State::Header;
    bool failed_ = false;

    std::array<std::byte, kDirectFrameHeaderBytes> header_buf_{};
    std::size_t header_filled_ = 0;

    DirectFrameType current_type_ = DirectFrameType::ControlJson;
    std::uint16_t current_flags_ = 0;
    std::uint32_t current_length_ = 0;

    std::vector<std::byte> payload_buf_;
    std::size_t payload_filled_ = 0;
};

} // namespace works::dreamteam::xiascreen::protocol
