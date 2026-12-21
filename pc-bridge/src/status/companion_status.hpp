#pragma once

#include "session/stream_controls.hpp"
#include "xiascreen/protocol/scrcpy_protocol.hpp"
#include "xiascreen/version.hpp"
#include "xiascreen/watchdog/session_watchdog.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace works::dreamteam::xiascreen::status {

// Fixed phone-facing loopback port mapped via `adb -s SERIAL reverse --no-rebind`.
inline constexpr std::uint16_t kCompanionStatusRemotePort = 18765;
inline constexpr std::string_view kCompanionStatusPath = "/status";
inline constexpr std::string_view kCompanionDisconnectPath = "/disconnect";
inline constexpr std::string_view kCompanionSessionHeader = "X-XiaScreen-Session";

struct ControlStatus {
    session::StreamControls capabilities;
    session::StreamChoice selected;
    std::uint32_t auto_size;
    std::uint32_t auto_fps;
    std::string change;
};

struct CompanionStatusSnapshot {
    std::string app_id{kAppId};
    std::string session_id;
    watchdog::SessionState state = watchdog::SessionState::Idle;
    std::string transport; // "usb", "wifi", or ""
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint64_t video_frames = 0;
    std::uint64_t video_bytes = 0;
    std::uint64_t audio_packets = 0;
    std::uint64_t audio_bytes = 0;
    std::size_t clients = 0;
    std::string video_codec;
    std::string audio_codec;
    std::optional<ControlStatus> controls;
};

[[nodiscard]] std::string generate_opaque_session_id();
[[nodiscard]] std::string_view transport_for_serial(std::string_view serial) noexcept;
[[nodiscard]] std::string_view codec_to_status_string(std::optional<protocol::CodecId> codec) noexcept;
[[nodiscard]] std::string escape_json_string(std::string_view raw);

[[nodiscard]] CompanionStatusSnapshot build_companion_status_snapshot(
    watchdog::SessionState state,
    std::string_view active_serial,
    std::string_view session_id,
    const std::optional<session::SessionMetrics>& metrics,
    std::size_t clients);

[[nodiscard]] std::string serialize_companion_status_json(const CompanionStatusSnapshot& snapshot);

} // namespace works::dreamteam::xiascreen::status
