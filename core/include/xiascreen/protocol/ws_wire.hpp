#pragma once

#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::protocol {

// XiaScreen zero-transcode WebSocket binary envelope (20-byte header + raw media bytes).
// [0]    uint8  type: 0x01=video, 0x02=audio, 0x03=session_geometry
// [1]    uint8  flags: bit0=config, bit1=keyframe, bit2=client_resized
// [2..3] uint16 reserved (0)
// [4..11]  uint64 pts_us (big-endian)
// [12..19] uint64 capture_wall_us (big-endian)
inline constexpr std::size_t kWsMediaEnvelopeHeaderBytes = 20;

enum class WsMediaType : std::uint8_t {
    Video = 0x01,
    Audio = 0x02,
    SessionGeometry = 0x03,
};

inline constexpr std::uint8_t kWsFlagConfig = 1U << 0;
inline constexpr std::uint8_t kWsFlagKeyFrame = 1U << 1;
inline constexpr std::uint8_t kWsFlagClientResized = 1U << 2;

enum class WsOpcode : std::uint8_t {
    Continuation = 0x0,
    Text = 0x1,
    Binary = 0x2,
    Close = 0x8,
    Ping = 0x9,
    Pong = 0xA,
};

struct WsFrame {
    bool fin = true;
    WsOpcode opcode = WsOpcode::Binary;
    std::vector<std::byte> payload;
};

struct WsDecodeResult {
    std::optional<WsFrame> frame;
    std::size_t bytes_consumed = 0;
    bool protocol_error = false;
};

[[nodiscard]] std::string compute_ws_accept_key(std::string_view sec_websocket_key);

[[nodiscard]] std::vector<std::byte> encode_ws_server_frame(WsOpcode opcode, std::span<const std::byte> payload);
[[nodiscard]] std::vector<std::byte> encode_ws_text_frame(std::string_view text);

// Decodes one RFC 6455 frame from a client buffer (unmasks client-masked payloads).
// Returns bytes_consumed==0 and !protocol_error when more bytes are needed.
[[nodiscard]] WsDecodeResult decode_ws_frame(
    std::span<const std::byte> buffer,
    std::size_t max_payload_bytes = 1024U * 1024U);

[[nodiscard]] std::vector<std::byte> build_media_envelope(
    WsMediaType type,
    std::uint8_t flags,
    std::uint64_t pts_us,
    std::uint64_t capture_wall_us,
    std::span<const std::byte> payload);

[[nodiscard]] std::vector<std::byte> build_session_geometry_envelope(
    const SessionMeta& session,
    CodecId video_codec,
    CodecId audio_codec,
    std::uint64_t wall_us);

} // namespace works::dreamteam::xiascreen::protocol
