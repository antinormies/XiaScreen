#include "session/stream_controls.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <utility>

namespace works::dreamteam::xiascreen::session {
namespace {

constexpr std::array<std::string_view, 8> kQualities{"auto", "native", "360", "480", "720", "1080", "1440", "2160"};

std::uint32_t number(std::string_view text) {
    if (text.empty()) return 0;
    std::uint32_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc{} && end == text.data() + text.size() ? value : 0U;
}

void parse_size(std::string_view text, DisplayInfo& info) {
    text = text.substr(0, text.find_first_of("/ \t\r\n"));
    const auto x = text.find('x');
    if (x == text.npos) return;
    const auto width = number(text.substr(0, x));
    const auto height = number(text.substr(x + 1));
    if (width > 0 && height > 0 && width <= 32768 && height <= 32768) {
        info.width = width;
        info.height = height;
    }
}

} // namespace

DisplayInfo parse_display_info(std::string_view output, std::string_view virtual_display) {
    DisplayInfo info;
    if (!virtual_display.empty()) {
        parse_size(virtual_display, info);
    } else {
        for (const std::string_view prefix : {"Physical size: ", "Override size: "}) {
            if (const auto at = output.find(prefix); at != output.npos) {
                parse_size(output.substr(at + prefix.size()), info);
            }
        }
    }
    if (const auto modes = output.find("supportedModes"); modes != output.npos) {
        output.remove_prefix(modes);
        while (info.refresh_rates.size() < 64U) {
            const auto pos = output.find("fps=");
            if (pos == output.npos) break;
            output.remove_prefix(pos + 4U);
            double fps = 0;
            const auto parsed = std::from_chars(output.data(), output.data() + output.size(), fps);
            if (parsed.ec == std::errc{} && fps >= 1.0 && fps <= 1000.0) {
                info.refresh_rates.push_back(static_cast<std::uint32_t>(std::round(fps)));
            }
        }
    }
    return info;
}

std::optional<StreamChoice> parse_stream_choice(std::string_view quality, std::string_view fps) {
    const auto rate = number(fps);
    if (std::ranges::find(kQualities, quality) == kQualities.end() ||
        rate > 1000 || std::to_string(rate) != fps) {
        return std::nullopt;
    }
    return StreamChoice{std::string(quality), rate};
}

StreamControls::StreamControls(DisplayInfo display, bool wireless, const StreamOptions& options)
    : display_(std::move(display)) {
    const auto source = std::min(display_.width, display_.height);
    const auto max_size = options.max_size.value_or(0);
    for (const auto q : kQualities) {
        if (q == "auto" || !source) continue;
        const auto short_edge = (q == "native") ? source : number(q);
        if (short_edge > source || (wireless && short_edge > 1440U)) continue;
        if (max_size && target_size(q) > max_size) continue;
        qualities_.emplace_back(q);
    }
    if (display_.refresh_rates.empty()) return;
    auto ceiling = std::ranges::max(display_.refresh_rates);
    if (options.max_fps.value_or(0)) ceiling = std::min(ceiling, *options.max_fps);
    rates_ = {24, 30, 60, 90, 120};
    rates_.insert(rates_.end(), display_.refresh_rates.begin(), display_.refresh_rates.end());
    std::erase_if(rates_, [ceiling](auto fps) { return fps > ceiling || fps < 1; });
    std::ranges::sort(rates_);
    rates_.erase(std::unique(rates_.begin(), rates_.end()), rates_.end());
}

std::uint32_t StreamControls::target_size(std::string_view quality) const {
    const auto [minor, major] = std::minmax(display_.width, display_.height);
    if (quality == "native") return major;
    return minor ? (number(quality) * major + minor - 1U) / minor : 0U;
}

bool StreamControls::allows(const StreamChoice& choice) const {
    return std::ranges::find(qualities_, choice.quality) != qualities_.end() &&
           (!choice.fps || std::ranges::binary_search(rates_, choice.fps));
}

ScrcpyLaunchConfig StreamControls::configure(ScrcpyLaunchConfig base, const StreamChoice& choice) const {
    if (choice.quality != "auto") {
        base.max_size = choice.quality == "native" ? 0U : target_size(choice.quality);
        base.downsize_on_error = false;
    }
    if (choice.fps) base.max_fps = choice.fps;
    return base;
}

bool StreamControls::matches(const StreamChoice& choice, std::uint32_t width, std::uint32_t height) const {
    if (choice.quality == "auto") return true;
    // Rotation swaps axes. Encoders may round either dimension down to a block boundary.
    const auto target = target_size(choice.quality);
    const auto minor = choice.quality == "native" ? std::min(display_.width, display_.height) : number(choice.quality);
    const auto aligned = [](auto actual, auto expected) {
        return actual > 0 && actual <= expected && expected - actual < 16U;
    };
    return aligned(std::max(width, height), target) && aligned(std::min(width, height), minor);
}

} // namespace works::dreamteam::xiascreen::session
