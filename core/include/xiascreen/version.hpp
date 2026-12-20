#pragma once

#include <cstdint>
#include <string_view>

namespace works::dreamteam::xiascreen {

inline constexpr std::string_view kAppId = "works.dreamteam.xiascreen";
inline constexpr std::string_view kAppName = "XiaScreen";
inline constexpr std::string_view kAppVersion = "0.1.0";
inline constexpr std::string_view kScrcpyServerVersion = "5.1";
inline constexpr std::string_view kDefaultListenHost = "127.0.0.1";
inline constexpr std::uint16_t kDefaultListenPort = 8765;
inline constexpr std::uint32_t kTargetWidth = 1920;
inline constexpr std::uint32_t kTargetHeight = 1080;
inline constexpr std::uint32_t kTargetFps = 60;

} // namespace works::dreamteam::xiascreen
