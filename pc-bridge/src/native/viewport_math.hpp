#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace works::dreamteam::xiascreen::native {

struct ViewportRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

struct DevicePoint {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

// Computes an aspect-preserving letterboxed rectangle inside a window surface.
[[nodiscard]] inline ViewportRect compute_letterbox_rect(
    float window_w,
    float window_h,
    std::uint32_t content_w,
    std::uint32_t content_h) noexcept {
    if (window_w <= 0.0f || window_h <= 0.0f || content_w == 0U || content_h == 0U) {
        return {};
    }

    const double cw = static_cast<double>(content_w);
    const double ch = static_cast<double>(content_h);
    const double ww = static_cast<double>(window_w);
    const double wh = static_cast<double>(window_h);

    ViewportRect rect;
    if (cw * wh > ch * ww) {
        rect.w = window_w;
        rect.h = static_cast<float>((ww * ch) / cw);
        rect.x = 0.0f;
        rect.y = (window_h - rect.h) * 0.5f;
    } else {
        rect.h = window_h;
        rect.w = static_cast<float>((wh * cw) / ch);
        rect.y = 0.0f;
        rect.x = (window_w - rect.w) * 0.5f;
    }
    return rect;
}

// Maps window coordinates into Android device pixel coordinates.
// If `clamp_to_bounds` is false, coordinates in the letterbox bars return std::nullopt.
[[nodiscard]] inline std::optional<DevicePoint> map_window_to_device(
    float win_x,
    float win_y,
    const ViewportRect& dst,
    std::uint32_t device_w,
    std::uint32_t device_h,
    bool clamp_to_bounds = false) noexcept {
    if (dst.w <= 0.0f || dst.h <= 0.0f || device_w == 0U || device_h == 0U) {
        return std::nullopt;
    }

    float rel_x = (win_x - dst.x) / dst.w;
    float rel_y = (win_y - dst.y) / dst.h;

    if (!clamp_to_bounds && (rel_x < 0.0f || rel_x > 1.0f || rel_y < 0.0f || rel_y > 1.0f)) {
        return std::nullopt;
    }

    rel_x = std::clamp(rel_x, 0.0f, 1.0f);
    rel_y = std::clamp(rel_y, 0.0f, 1.0f);

    const auto max_x = static_cast<std::int32_t>(device_w > 0U ? device_w - 1U : 0U);
    const auto max_y = static_cast<std::int32_t>(device_h > 0U ? device_h - 1U : 0U);

    return DevicePoint{
        .x = std::clamp(static_cast<std::int32_t>(std::lround(rel_x * static_cast<float>(max_x))), 0, max_x),
        .y = std::clamp(static_cast<std::int32_t>(std::lround(rel_y * static_cast<float>(max_y))), 0, max_y),
    };
}

} // namespace works::dreamteam::xiascreen::native
