#pragma once

#include "session/stream_options.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::session {

struct DisplayInfo {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint32_t> refresh_rates;
};

struct StreamChoice {
    std::string quality{"auto"};
    std::uint32_t fps = 0; // 0 restores the PC preset.
    bool operator==(const StreamChoice&) const = default;
};

[[nodiscard]] DisplayInfo parse_display_info(std::string_view output, std::string_view virtual_display = {});
[[nodiscard]] std::optional<StreamChoice> parse_stream_choice(
    std::string_view quality, std::string_view fps);

// Bound to one ADB route. Targets name the short edge, scrcpy limits the long edge.
class StreamControls {
public:
    StreamControls(DisplayInfo display, bool wireless, const StreamOptions& options);
    [[nodiscard]] bool allows(const StreamChoice& choice) const;
    [[nodiscard]] ScrcpyLaunchConfig configure(ScrcpyLaunchConfig base, const StreamChoice& choice) const;
    [[nodiscard]] bool matches(const StreamChoice& choice, std::uint32_t width, std::uint32_t height) const;

    [[nodiscard]] const DisplayInfo& display() const noexcept { return display_; }
    [[nodiscard]] const auto& qualities() const noexcept { return qualities_; }
    [[nodiscard]] const auto& rates() const noexcept { return rates_; }

private:
    [[nodiscard]] std::uint32_t target_size(std::string_view quality) const;
    DisplayInfo display_;
    std::vector<std::string> qualities_{"auto"};
    std::vector<std::uint32_t> rates_;
};

} // namespace works::dreamteam::xiascreen::session
