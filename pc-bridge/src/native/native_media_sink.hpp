#pragma once

#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace works::dreamteam::xiascreen::native {

// Pure C++20 in-process media tap connecting ScrcpySession directly to a native PC viewer
// without WebSocket framing, loopback TCP, or browser IPC overhead.
class NativeMediaSink {
public:
    virtual ~NativeMediaSink() = default;

    virtual void on_session_status(
        std::string_view state,
        std::string_view device_name,
        std::string_view transport,
        std::string_view message) = 0;

    virtual void on_video_format(
        protocol::CodecId codec,
        std::uint32_t width,
        std::uint32_t height) = 0;

    virtual void on_video_packet(
        const protocol::MediaPacketHeader& header,
        std::span<const std::byte> payload) = 0;

    virtual void on_audio_codec(protocol::CodecId codec) = 0;

    virtual void on_audio_packet(
        const protocol::MediaPacketHeader& header,
        std::span<const std::byte> payload) = 0;

    virtual void on_stream_reset() = 0;
};

} // namespace works::dreamteam::xiascreen::native
