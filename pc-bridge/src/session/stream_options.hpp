#pragma once

#include "adb/adb_client.hpp"
#include "session/scrcpy_session.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace works::dreamteam::xiascreen::session {

// Keep command-line overrides separate from the defaults of the currently attached phone.
struct StreamOptions {
    std::string preset{"auto"};
    std::optional<std::string> video_codec;
    std::optional<std::uint32_t> video_bitrate_bps;
    std::optional<std::uint32_t> max_size;
    std::optional<std::uint32_t> max_fps;
    std::string virtual_display;
    bool enable_audio = true;

    [[nodiscard]] std::string_view preset_for(std::string_view serial) const noexcept {
        if (serial.empty()) return {};
        if (preset != "auto") return preset;
        return adb::is_wireless_serial(serial) ? "wireless" : "gaming";
    }

    [[nodiscard]] ScrcpyLaunchConfig config_for(
        std::string_view serial, bool prefer_h264 = false) const {
        ScrcpyLaunchConfig config;
        const auto selected = preset_for(serial);
        if (selected == "wireless") {
            config.video_codec = preset == "auto" && prefer_h264 ? "h264" : "h265";
            // Give AVC a chance at the requested size before scrcpy scales down a failed HEVC session.
            config.downsize_on_error = preset != "auto" || video_codec.has_value() || prefer_h264;
            config.max_size = 0U;
            config.max_fps = 0U;
            config.video_bitrate_bps = 1600000U;
        } else if (selected == "quality") {
            config.max_size = 0U;
            config.video_bitrate_bps = 16000000U;
        }
        if (video_codec) config.video_codec = *video_codec;
        if (video_bitrate_bps) config.video_bitrate_bps = *video_bitrate_bps;
        if (max_size) config.max_size = *max_size;
        if (max_fps) config.max_fps = *max_fps;
        config.virtual_display = virtual_display;
        config.enable_audio = enable_audio;
        return config;
    }
};

} // namespace works::dreamteam::xiascreen::session
