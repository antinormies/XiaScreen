#include "native/sdl_native_viewer.hpp"
#include "native/sidebar_state.hpp"
#include "platform/platform.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string_view>

namespace works::dreamteam::xiascreen::native {

namespace {

constexpr std::size_t kMaxPendingVideoPackets = 120U;
constexpr std::size_t kMaxPendingAudioPackets = 48U;
constexpr int kAudioMaxQueuedMs = 90;
constexpr int kAudioBytesPerMs =
    (NativeAudioDecoder::kOutputSampleRate * NativeAudioDecoder::kOutputChannels * static_cast<int>(sizeof(float))) / 1000;

struct SdlWindowDeleter {
    void operator()(SDL_Window* w) const noexcept {
        if (w) {
            SDL_DestroyWindow(w);
        }
    }
};

struct SdlRendererDeleter {
    void operator()(SDL_Renderer* r) const noexcept {
        if (r) {
            SDL_DestroyRenderer(r);
        }
    }
};

struct SdlTextureDeleter {
    void operator()(SDL_Texture* t) const noexcept {
        if (t) {
            SDL_DestroyTexture(t);
        }
    }
};

struct SdlAudioStreamDeleter {
    void operator()(SDL_AudioStream* s) const noexcept {
        if (s) {
            SDL_DestroyAudioStream(s);
        }
    }
};

[[nodiscard]] SDL_Colorspace to_sdl_colorspace(AVColorSpace space, AVColorRange range) noexcept {
    const bool full = (range == AVCOL_RANGE_JPEG);
    switch (space) {
        case AVCOL_SPC_BT709:
        case AVCOL_SPC_RGB:
        case AVCOL_SPC_UNSPECIFIED:
        case AVCOL_SPC_YCGCO:
            return full ? SDL_COLORSPACE_BT709_FULL : SDL_COLORSPACE_BT709_LIMITED;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
            return full ? SDL_COLORSPACE_BT601_FULL : SDL_COLORSPACE_BT601_LIMITED;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:
            return full ? SDL_COLORSPACE_BT2020_FULL : SDL_COLORSPACE_BT2020_LIMITED;
        default:
            return SDL_COLORSPACE_BT709_LIMITED;
    }
}

[[nodiscard]] std::string format_fixed(double value, int decimals) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(decimals) << value;
    return oss.str();
}

constexpr std::array<const char*, 4> kListenerActions{"connect", "reconnect", "check", "disconnect"};
constexpr std::array<const char*, 4> kListenerLabels{"Connect", "Reconnect", "Check connection", "Disconnect"};

constexpr float kSidebarWidth = 320.0f;
constexpr float kSidebarPad = 14.0f;
constexpr float kTextCharW = 8.0f;
constexpr float kTextLineH = 11.0f;

struct Color {
    Uint8 r = 0;
    Uint8 g = 0;
    Uint8 b = 0;
    Uint8 a = 255;
};

constexpr Color kColSidebarBg{14, 20, 30};
constexpr Color kColCard{21, 30, 44};
constexpr Color kColCardBorder{38, 54, 76};
constexpr Color kColTrack{9, 14, 22};
constexpr Color kColText{232, 240, 250};
constexpr Color kColMuted{150, 168, 194};
constexpr Color kColFaint{98, 116, 143};
constexpr Color kColMint{70, 225, 190};
constexpr Color kColBlue{96, 162, 255};
constexpr Color kColAmber{255, 189, 92};
constexpr Color kColError{255, 152, 116};

[[nodiscard]] Color mix_color(Color a, Color b, float t) noexcept {
    const float clamped = std::clamp(t, 0.0f, 1.0f);
    const auto blend = [clamped](Uint8 x, Uint8 y) {
        return static_cast<Uint8>(std::lround(static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * clamped));
    };
    return Color{blend(a.r, b.r), blend(a.g, b.g), blend(a.b, b.b), a.a};
}

void set_render_color(SDL_Renderer* renderer, Color color) {
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
}

void fill_rounded_rect(SDL_Renderer* renderer, const SDL_FRect& rect, float radius, Color color) {
    if (rect.w <= 0.0f || rect.h <= 0.0f) {
        return;
    }
    const float r = std::clamp(radius, 0.0f, std::min(rect.w, rect.h) * 0.5f);
    set_render_color(renderer, color);
    if (r <= 0.5f) {
        SDL_RenderFillRect(renderer, &rect);
        return;
    }
    const SDL_FRect body{rect.x, rect.y + r, rect.w, rect.h - 2.0f * r};
    SDL_RenderFillRect(renderer, &body);
    const SDL_FRect middle{rect.x + r, rect.y, rect.w - 2.0f * r, rect.h};
    SDL_RenderFillRect(renderer, &middle);
    const int steps = std::max(1, static_cast<int>(std::ceil(r)));
    for (int i = 0; i < steps; ++i) {
        const float dy = r - (static_cast<float>(i) + 0.5f);
        const float inset = r - std::sqrt(std::max(0.0f, r * r - dy * dy));
        const SDL_FRect top{rect.x + inset, rect.y + static_cast<float>(i), rect.w - 2.0f * inset, 1.0f};
        const SDL_FRect bottom{
            rect.x + inset,
            rect.y + rect.h - 1.0f - static_cast<float>(i),
            rect.w - 2.0f * inset,
            1.0f,
        };
        SDL_RenderFillRect(renderer, &top);
        SDL_RenderFillRect(renderer, &bottom);
    }
}

void draw_panel(SDL_Renderer* renderer, const SDL_FRect& rect, float radius, Color fill, Color border) {
    if (rect.w <= 1.0f || rect.h <= 1.0f) {
        return;
    }
    fill_rounded_rect(renderer, rect, radius, border);
    const SDL_FRect inner{rect.x + 1.0f, rect.y + 1.0f, rect.w - 2.0f, rect.h - 2.0f};
    fill_rounded_rect(renderer, inner, std::max(0.0f, radius - 1.0f), fill);
}

[[nodiscard]] float text_width(std::string_view text, float scale = 1.0f) noexcept {
    return static_cast<float>(text.size()) * kTextCharW * scale;
}

void draw_text(
    SDL_Renderer* renderer,
    float x,
    float y,
    std::string_view text,
    Color color,
    float scale = 1.0f) {
    if (text.empty() || scale <= 0.0f) {
        return;
    }
    const std::string owned(text);
    set_render_color(renderer, color);
    if (scale == 1.0f) {
        SDL_RenderDebugText(renderer, x, y, owned.c_str());
        return;
    }
    float old_x = 1.0f;
    float old_y = 1.0f;
    SDL_GetRenderScale(renderer, &old_x, &old_y);
    SDL_SetRenderScale(renderer, old_x * scale, old_y * scale);
    SDL_RenderDebugText(renderer, x / scale, y / scale, owned.c_str());
    SDL_SetRenderScale(renderer, old_x, old_y);
}

void draw_text_right(
    SDL_Renderer* renderer,
    float right_x,
    float y,
    std::string_view text,
    Color color,
    float scale = 1.0f) {
    draw_text(renderer, right_x - text_width(text, scale), y, text, color, scale);
}

[[nodiscard]] std::string fit_text(std::string_view text, float max_width) {
    if (max_width < kTextCharW) {
        return {};
    }
    const std::size_t max_chars = static_cast<std::size_t>(max_width / kTextCharW);
    if (text.size() <= max_chars) {
        return std::string(text);
    }
    if (max_chars <= 2U) {
        return std::string(text.substr(0U, max_chars));
    }
    return std::string(text.substr(0U, max_chars - 2U)) + "..";
}

[[nodiscard]] std::vector<std::string> wrap_text(std::string_view text, float max_width) {
    const std::size_t max_chars = std::max<std::size_t>(
        1U, static_cast<std::size_t>(std::max(0.0f, max_width) / kTextCharW));
    std::vector<std::string> lines;
    std::string_view remaining = text;
    while (!remaining.empty()) {
        if (remaining.front() == '\n') {
            lines.emplace_back();
            remaining.remove_prefix(1U);
            continue;
        }
        if (remaining.front() == '\r') {
            remaining.remove_prefix(1U);
            continue;
        }
        const std::size_t limit = std::min(remaining.size(), max_chars);
        std::size_t break_pos = limit;
        if (limit < remaining.size()) {
            for (std::size_t i = limit; i > 0U; --i) {
                const char ch = remaining[i - 1U];
                if (ch == ' ' || ch == '\n') {
                    break_pos = i;
                    break;
                }
            }
        } else {
            const std::size_t newline = remaining.find('\n');
            if (newline != std::string_view::npos) {
                break_pos = newline;
            }
        }
        std::string line(remaining.substr(0U, break_pos));
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r')) {
            line.pop_back();
        }
        if (!line.empty() || lines.empty()) {
            lines.push_back(std::move(line));
        }
        remaining.remove_prefix(break_pos);
        while (!remaining.empty() && (remaining.front() == ' ' || remaining.front() == '\t')) {
            remaining.remove_prefix(1U);
        }
        if (!remaining.empty() && remaining.front() == '\n') {
            remaining.remove_prefix(1U);
        }
    }
    return lines;
}

struct SidebarGeometry {
    bool visible = false;
    float x = 0.0f;
    float w = 0.0f;
    float content_w = 0.0f;
    std::array<SDL_FRect, 4> buttons{};
};

std::array<SDL_FRect, 4> layout_sidebar_buttons(float sidebar_x, float sidebar_w, float height) {
    const bool compact = height < 380.0f;
    const float pad = compact ? 10.0f : kSidebarPad;
    const float gap = compact ? 6.0f : 8.0f;
    const float button_h = compact ? 26.0f : 30.0f;
    const float inner_w = std::max(40.0f, sidebar_w - pad * 2.0f);
    const bool single_col = inner_w < 164.0f;
    const int rows = single_col ? 4 : 2;
    const float button_w = single_col ? inner_w : (inner_w - gap) * 0.5f;
    const float total_h =
        static_cast<float>(rows) * button_h + static_cast<float>(rows - 1) * gap;
    const float top = std::max(4.0f, height - pad - total_h);
    std::array<SDL_FRect, 4> rects{};
    for (std::size_t i = 0; i < rects.size(); ++i) {
        const int col = single_col ? 0 : static_cast<int>(i % 2U);
        const int row = single_col ? static_cast<int>(i) : static_cast<int>(i / 2U);
        rects[i] = SDL_FRect{
            sidebar_x + pad + static_cast<float>(col) * (button_w + gap),
            top + static_cast<float>(row) * (button_h + gap),
            button_w,
            button_h,
        };
    }
    return rects;
}

[[nodiscard]] SidebarGeometry compute_sidebar_geometry(int out_w, int out_h, bool show_sidebar) {
    SidebarGeometry geometry;
    const float ow = static_cast<float>(std::max(0, out_w));
    const float oh = static_cast<float>(std::max(0, out_h));
    geometry.visible = show_sidebar && ow > 0.0f;
    geometry.w = geometry.visible ? std::min(kSidebarWidth, ow) : 0.0f;
    geometry.x = ow - geometry.w;
    geometry.content_w = ow - geometry.w;
    if (geometry.visible) {
        geometry.buttons = layout_sidebar_buttons(geometry.x, geometry.w, oh);
    }
    return geometry;
}

int hit_test_listener_controls(
    const std::array<SDL_FRect, 4>& rects,
    const std::array<bool, 4>& enabled,
    float x,
    float y) {
    for (std::size_t i = 0; i < rects.size(); ++i) {
        if (!enabled[i]) {
            continue;
        }
        const SDL_FRect& r = rects[i];
        if (x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

struct SidebarModel {
    std::string state;
    std::string device;
    std::string transport;
    std::string message;
    NativeStatsSnapshot snap;
    bool live = false;
    bool has_listener = false;
    bool smoothing_active = false;
    std::uint32_t wifi_buffer_ms = 0;
};

struct StatusStyle {
    std::string label;
    Color color;
};

[[nodiscard]] StatusStyle status_style(std::string_view state, std::string_view message) {
    std::string label = status_label(state, message);
    Color color = kColMuted;
    if (label == "LIVE") {
        color = kColMint;
    } else if (label == "PAIRING" || label == "RECONNECTING" || label == "DISCONNECTED") {
        color = kColAmber;
    } else if (label == "CONNECTING" || label == "LISTENING" || label == "WAITING") {
        color = kColBlue;
    } else if (label == "ERROR") {
        color = kColError;
    }
    return StatusStyle{std::move(label), color};
}

struct LinkStyle {
    std::string label;
    Color color;
};

[[nodiscard]] LinkStyle link_style(std::string_view transport) {
    if (transport == "usb") return LinkStyle{"USB", kColBlue};
    if (transport == "wifi") return LinkStyle{"WI-FI", kColMint};
    if (transport.empty()) return LinkStyle{"", kColFaint};
    return LinkStyle{ascii_upper(transport), kColMuted};
}

void draw_section_heading(
    SDL_Renderer* renderer,
    float x,
    float y,
    float width,
    std::string_view label,
    Color accent,
    std::string_view hint = {}) {
    set_render_color(renderer, accent);
    const SDL_FRect bar{x, y + 1.0f, 3.0f, 7.0f};
    SDL_RenderFillRect(renderer, &bar);
    draw_text(renderer, x + 9.0f, y, label, kColText, 1.0f);
    if (!hint.empty()) {
        draw_text_right(renderer, x + width, y, hint, kColFaint, 1.0f);
    }
}

void draw_metric_tile(
    SDL_Renderer* renderer,
    const SDL_FRect& tile,
    std::string_view label,
    std::string_view value,
    float fraction,
    Color accent,
    bool compact) {
    draw_panel(renderer, tile, 8.0f, kColCard, kColCardBorder);
    if (tile.h > 20.0f) {
        set_render_color(renderer, accent);
        const SDL_FRect stripe{tile.x + 1.0f, tile.y + 10.0f, 3.0f, tile.h - 20.0f};
        SDL_RenderFillRect(renderer, &stripe);
    }
    draw_text(renderer, tile.x + 11.0f, tile.y + 8.0f, fit_text(label, tile.w - 20.0f), kColMuted, 1.0f);

    float value_scale = compact ? 2.0f : 3.0f;
    const float value_avail_w = std::max(10.0f, tile.w - 20.0f);
    while (value_scale > 1.0f && text_width(value, value_scale) > value_avail_w) {
        value_scale -= 1.0f;
    }
    const Color value_color = mix_color(accent, Color{255, 255, 255}, 0.35f);
    draw_text(renderer, tile.x + 10.0f, tile.y + (compact ? 19.0f : 23.0f), value, value_color, value_scale);

    const float bar_x = tile.x + 10.0f;
    const float bar_w = std::max(10.0f, tile.w - 20.0f);
    const float bar_y = tile.y + tile.h - 11.0f;
    const float bar_h = 4.0f;
    fill_rounded_rect(renderer, SDL_FRect{bar_x, bar_y, bar_w, bar_h}, 2.0f, kColTrack);
    const float clamped = std::clamp(fraction, 0.0f, 1.0f);
    if (clamped > 0.0f) {
        const float fill_w = std::clamp(bar_w * clamped, 2.0f, bar_w);
        fill_rounded_rect(renderer, SDL_FRect{bar_x, bar_y, fill_w, bar_h}, 2.0f, accent);
    }
}

void draw_sidebar_button(
    SDL_Renderer* renderer,
    const SDL_FRect& rect,
    const char* label,
    Color accent,
    bool enabled) {
    const Color fill = enabled ? mix_color(kColCard, accent, 0.24f) : mix_color(kColCard, kColSidebarBg, 0.22f);
    const Color border = enabled ? mix_color(kColCardBorder, accent, 0.72f)
                                 : mix_color(kColCardBorder, kColCard, 0.35f);
    const Color text_color = enabled ? mix_color(accent, Color{255, 255, 255}, 0.62f) : kColFaint;
    draw_panel(renderer, rect, 6.0f, fill, border);
    const std::string shown = fit_text(label, rect.w - 8.0f);
    const float tx = rect.x + std::max(4.0f, (rect.w - text_width(shown)) * 0.5f);
    const float ty = rect.y + std::max(0.0f, (rect.h - 8.0f) * 0.5f);
    draw_text(renderer, tx, ty, shown, text_color, 1.0f);
}

void draw_sidebar_content(
    SDL_Renderer* renderer,
    float ox,
    float width,
    float height,
    const SidebarModel& model) {
    if (width <= 0.0f || height <= 0.0f) {
        return;
    }
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    set_render_color(renderer, kColSidebarBg);
    const SDL_FRect background{ox, 0.0f, width, height};
    SDL_RenderFillRect(renderer, &background);
    set_render_color(renderer, kColCardBorder);
    const SDL_FRect divider{ox, 0.0f, 1.0f, height};
    SDL_RenderFillRect(renderer, &divider);

    const bool compact = height < 380.0f;
    const float pad = compact ? 10.0f : kSidebarPad;
    const float inner_x = ox + pad;
    const float inner_w = std::max(40.0f, width - pad * 2.0f);
    const auto buttons = layout_sidebar_buttons(ox, width, height);

    const float controls_label_y = buttons[0].y - (compact ? 13.0f : 16.0f);
    const float panel_y = controls_label_y - (compact ? 4.0f : 6.0f);
    const float panel_bottom = height - std::max(4.0f, pad - 6.0f);
    const float content_bottom = std::max(0.0f, panel_y - (compact ? 6.0f : 8.0f));

    float y = compact ? 8.0f : 14.0f;
    draw_text(renderer, inner_x, y, "Xia", kColText, 2.0f);
    draw_text(renderer, inner_x + 3.0f * kTextCharW * 2.0f, y, "Screen", kColMint, 2.0f);
    if (!compact) {
        draw_text(renderer, inner_x, y + 20.0f, "NATIVE PC RECEIVER", kColMuted, 1.0f);
    }
    const float rule_y = compact ? (y + 19.0f) : (y + 32.0f);
    set_render_color(renderer, kColCardBorder);
    const SDL_FRect rule{inner_x, rule_y, inner_w, 1.0f};
    SDL_RenderFillRect(renderer, &rule);
    set_render_color(renderer, kColMint);
    const SDL_FRect rule_accent{inner_x, rule_y, std::min(34.0f, inner_w), 2.0f};
    SDL_RenderFillRect(renderer, &rule_accent);
    y = rule_y + 9.0f;

    // Session status card.
    {
        const StatusStyle status = status_style(model.state, model.message);
        const LinkStyle link = link_style(model.transport);
        const float card_pad = 10.0f;
        const float wrap_w = std::max(40.0f, inner_w - card_pad * 2.0f);
        const auto lines = wrap_text(model.message, wrap_w);
        const float available = std::max(0.0f, content_bottom - y);
        const std::size_t max_lines =
            (available >= 38.0f) ? static_cast<std::size_t>((available - 38.0f) / kTextLineH) : 0U;
        const std::size_t line_count = std::min(lines.size(), max_lines);
        const bool truncated = line_count < lines.size();
        if (available >= 24.0f) {
            const float card_h = std::min(available, 38.0f + static_cast<float>(line_count) * kTextLineH);
            const SDL_FRect card{inner_x, y, inner_w, card_h};
            draw_panel(renderer, card, 7.0f, kColCard, kColCardBorder);
            if (card_h > 16.0f) {
                set_render_color(renderer, status.color);
                const SDL_FRect stripe{inner_x + 1.0f, y + 8.0f, 3.0f, card_h - 16.0f};
                SDL_RenderFillRect(renderer, &stripe);
            }

            const float badge_y = y + 7.0f;
            const float badge_w = text_width(status.label) + 14.0f;
            fill_rounded_rect(
                renderer,
                SDL_FRect{inner_x + card_pad, badge_y, badge_w, 14.0f},
                4.0f,
                mix_color(kColCard, status.color, 0.26f));
            draw_text(renderer, inner_x + card_pad + 7.0f, badge_y + 3.0f, status.label, status.color, 1.0f);
            if (!link.label.empty()) {
                draw_text_right(
                    renderer,
                    inner_x + inner_w - card_pad,
                    badge_y + 3.0f,
                    link.label,
                    link.color,
                    1.0f);
            }

            if (y + 29.0f <= y + card_h) {
                const std::string device_text = !model.device.empty() ? model.device
                    : model.state == "disconnected" ? "Listener off"
                    : model.state == "error" ? "Listener unavailable"
                    : (model.state.empty() || model.state == "idle") ? "Waiting for phone"
                    : "No phone connected";
                const Color device_color = model.device.empty() ? kColMuted : kColText;
                draw_text(
                    renderer,
                    inner_x + card_pad,
                    y + 23.0f,
                    fit_text(device_text, wrap_w),
                    device_color,
                    1.0f);
            }

            const bool pairing = is_pairing_message(model.message);
            const Color msg_color = (model.state == "error")
                                        ? kColError
                                        : (pairing ? kColAmber : Color{178, 195, 218});
            for (std::size_t i = 0; i < line_count; ++i) {
                std::string line = lines[i];
                const bool last_line = (i + 1U == line_count) && truncated;
                if (last_line) {
                    line = fit_text(line + "...", wrap_w);
                }
                draw_text(
                    renderer,
                    inner_x + card_pad,
                    y + 35.0f + static_cast<float>(i) * kTextLineH,
                    line,
                    msg_color,
                    1.0f);
            }
            y += card_h + (compact ? 8.0f : 11.0f);
        }
    }

    const auto& snap = model.snap;
    const bool has_stream_ui = model.live || snap.has_ingress_rate || snap.has_display_rate ||
                               model.state == "streaming";
    constexpr float kSectionHeadingH = 14.0f;
    if (!has_stream_ui) {
        const bool waiting_state =
            model.state.empty() || model.state == "idle" || model.state == "connecting";
        if (waiting_state && y + kSectionHeadingH + 4.0f <= content_bottom) {
            draw_section_heading(renderer, inner_x, y, inner_w, "LIVE STATS", kColMint);
            y += kSectionHeadingH;
            const std::string hint = is_pairing_message(model.message)
                ? "Approve the pairing request to start the stream."
                : "FPS, bitrate and stream details appear here once sharing starts.";
            const auto hint_lines = wrap_text(hint, std::max(20.0f, inner_w - 20.0f));
            const std::size_t fit_lines =
                y < content_bottom ? static_cast<std::size_t>((content_bottom - y) / kTextLineH) : 0U;
            const std::size_t shown_lines = std::min(hint_lines.size(), fit_lines);
            if (shown_lines > 0U) {
                const float card_h = static_cast<float>(shown_lines) * kTextLineH + 12.0f;
                draw_panel(renderer, SDL_FRect{inner_x, y, inner_w, card_h}, 7.0f, kColCard, kColCardBorder);
                for (std::size_t i = 0; i < shown_lines; ++i) {
                    draw_text(
                        renderer,
                        inner_x + 10.0f,
                        y + 6.0f + static_cast<float>(i) * kTextLineH,
                        hint_lines[i],
                        kColMuted,
                        1.0f);
                }
            }
        }
    }

    // Performance section: real measured FPS / bitrate and miniature gauges.
    if (has_stream_ui && y + kSectionHeadingH <= content_bottom) {
        draw_section_heading(renderer, inner_x, y, inner_w, "PERFORMANCE", kColMint);
        y += kSectionHeadingH;
        const float tile_h = compact ? 58.0f : 68.0f;
        const float tile_gap = 8.0f;
        const float tile_w = std::max(40.0f, (inner_w - tile_gap) * 0.5f);
        if (y + tile_h <= content_bottom) {
            const bool has_video = snap.has_ingress_rate || snap.has_display_rate || model.live;
            const std::string fps_value =
                snap.has_display_rate ? format_fixed(snap.displayed_fps, 1) : "--";
            const float fps_fraction =
                snap.has_display_rate ? static_cast<float>(snap.displayed_fps / 60.0) : 0.0f;
            const std::string mbps_value = snap.has_ingress_rate
                                               ? format_fixed(
                                                     snap.incoming_mbps,
                                                     snap.incoming_mbps >= 100.0 ? 1 : 2)
                                               : "--";
            const float mbps_fraction =
                snap.has_ingress_rate ? static_cast<float>(snap.incoming_mbps / 50.0) : 0.0f;

            draw_metric_tile(
                renderer,
                SDL_FRect{inner_x, y, tile_w, tile_h},
                "DISPLAY FPS",
                fps_value,
                fps_fraction,
                kColMint,
                compact);
            draw_metric_tile(
                renderer,
                SDL_FRect{inner_x + tile_w + tile_gap, y, tile_w, tile_h},
                "BITRATE Mbps",
                mbps_value,
                mbps_fraction,
                kColBlue,
                compact);
            y += tile_h + 8.0f;

            if (y + 11.0f <= content_bottom) {
                const std::string ingress = snap.has_ingress_rate ? format_fixed(snap.ingress_fps, 1) : "--";
                const std::string decoded = snap.has_ingress_rate ? format_fixed(snap.decoded_fps, 1) : "--";
                const std::string skipped = snap.has_display_rate ? format_fixed(snap.skipped_fps, 1) : "--";
                const std::string pipeline =
                    "IN " + ingress + "  DEC " + decoded + "  SKIP " + skipped;
                draw_text(renderer, inner_x, y, fit_text(pipeline, inner_w), kColMuted, 1.0f);
                y += 13.0f;
            }

            const float row_h = height >= 570.0f ? 24.0f : compact ? 14.0f : 16.0f;
            const auto draw_meter_row = [&](std::string_view label,
                                            const std::string& value,
                                            float fraction,
                                            Color color) {
                if (y + row_h > content_bottom) {
                    return;
                }
                draw_text(renderer, inner_x, y, label, kColMuted, 1.0f);
                draw_text_right(renderer, inner_x + inner_w, y, fit_text(value, inner_w * 0.62f), kColText, 1.0f);
                const SDL_FRect track{inner_x, y + 9.0f, inner_w, 3.0f};
                fill_rounded_rect(renderer, track, 1.5f, kColTrack);
                const float clamped = std::clamp(fraction, 0.0f, 1.0f);
                if (clamped > 0.0f) {
                    const float fill_w = std::clamp(inner_w * clamped, 2.0f, inner_w);
                    fill_rounded_rect(renderer, SDL_FRect{inner_x, y + 9.0f, fill_w, 3.0f}, 1.5f, color);
                }
                y += row_h;
            };

            const std::string decode_value =
                (has_video && snap.avg_decode_ms > 0.0) ? (format_fixed(snap.avg_decode_ms, 2) + " ms") : "--";
            draw_meter_row(
                "DECODE",
                decode_value,
                static_cast<float>(snap.avg_decode_ms / 20.0),
                kColAmber);

            const std::string queue_value =
                has_video ? (std::to_string(snap.video_queue_depth) + " queued") : "--";
            draw_meter_row(
                "QUEUE",
                queue_value,
                static_cast<float>(snap.video_queue_depth) / 30.0f,
                kColBlue);

            std::string audio_value = snap.audio_state == AudioOutputState::Waiting
                                          ? std::string("--")
                                          : std::string(to_string(snap.audio_state));
            if (snap.audio_buffered_ms > 0U || snap.audio_state == AudioOutputState::Playing ||
                snap.audio_state == AudioOutputState::Quiet) {
                audio_value += "  " + std::to_string(snap.audio_buffered_ms) + " ms";
            }
            draw_meter_row(
                "AUDIO",
                audio_value,
                static_cast<float>(snap.audio_buffered_ms) / 200.0f,
                kColMint);
        }
    }

    // Stream details.
    if (has_stream_ui && y + kSectionHeadingH + 11.0f <= content_bottom) {
        draw_section_heading(renderer, inner_x, y, inner_w, "STREAM", kColBlue);
        y += kSectionHeadingH;
        const auto draw_detail_row = [&](std::string_view label, std::string_view value) {
            if (y + 11.0f > content_bottom) {
                return false;
            }
            draw_text(renderer, inner_x, y, label, kColMuted, 1.0f);
            const float max_value_w = inner_w - text_width(label) - 12.0f;
            draw_text_right(
                renderer,
                inner_x + inner_w,
                y,
                fit_text(value, max_value_w),
                kColText,
                1.0f);
            y += height >= 570.0f ? 17.0f : 11.0f;
            return true;
        };
        const std::string resolution =
            (snap.width > 0U && snap.height > 0U)
                ? (std::to_string(snap.width) + "x" + std::to_string(snap.height))
                : "--";
        const std::string codec = format_codec_label(snap.video_codec);
        const std::string link_value = link_style(model.transport).label.empty()
                                           ? std::string("--")
                                           : link_style(model.transport).label;
        const std::string decoder = format_decoder_label(snap.decoder_backend);
        const std::string renderer_name = format_renderer_label(snap.renderer_name);

        if (draw_detail_row("Resolution", resolution) &&
            draw_detail_row("Codec", codec) &&
            draw_detail_row("Link", link_value) &&
            draw_detail_row("Decoder", decoder) &&
            draw_detail_row("Renderer", renderer_name)) {
            if (model.smoothing_active) {
                draw_detail_row("Wi-Fi buffer", std::to_string(model.wifi_buffer_ms) + " ms");
            }
        }
    }

    if (y + 42.0f <= content_bottom || !model.has_listener) {
        const float keys_y = model.has_listener ? content_bottom - 38.0f : panel_y;
        draw_section_heading(renderer, inner_x, keys_y, inner_w, "SHORTCUTS", kColBlue);
        draw_text(renderer, inner_x, keys_y + 14.0f, "F3 Sidebar   M Mute   F11 Fullscreen", kColMuted);
        draw_text(renderer, inner_x, keys_y + 27.0f,
                  is_pairing_message(model.message) ? "Alt+Y Approve    Alt+N Reject"
                                                    : "Alt+O Screen power    Alt+W Wi-Fi",
                  kColMuted);
    }
    if (!model.has_listener) return;

    // Controls panel pinned to the bottom so essential buttons stay usable at small heights.
    if (panel_bottom > panel_y + 4.0f) {
        draw_panel(
            renderer,
            SDL_FRect{inner_x - 6.0f, panel_y, inner_w + 12.0f, panel_bottom - panel_y},
            8.0f,
            kColCard,
            kColCardBorder);
    }
    draw_section_heading(
        renderer,
        inner_x,
        controls_label_y,
        inner_w,
        "CONTROLS",
        kColMint,
        "Alt+C/R/K/D");

    const std::array<Color, 4> button_accents{kColMint, kColBlue, kColBlue, kColAmber};
    const std::array<bool, 4> button_enabled =
        listener_control_states(model.state, model.has_listener);
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        draw_sidebar_button(
            renderer,
            buttons[i],
            kListenerLabels[i],
            button_accents[i],
            button_enabled[i]);
    }
}

} // namespace

SdlNativeViewer::SdlNativeViewer(NativeViewerConfig config, NativeControlCallbacks callbacks)
    : config_(std::move(config)),
      callbacks_(std::move(callbacks)),
      show_hud_(config_.show_hud),
      frame_pacer_(WifiPacerConfig{.target_delay_ms = config_.wifi_buffer_ms}) {}

SdlNativeViewer::~SdlNativeViewer() {
    request_quit();
    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        video_stopping_ = true;
    }
    video_queue_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        audio_stopping_ = true;
    }
    audio_queue_cv_.notify_all();
    if (video_thread_.joinable()) {
        video_thread_.request_stop();
        video_thread_.join();
    }
    if (audio_thread_.joinable()) {
        audio_thread_.request_stop();
        audio_thread_.join();
    }
}

void SdlNativeViewer::request_quit() noexcept {
    quit_requested_.store(true, std::memory_order_release);
    if (sdl_active_.load(std::memory_order_acquire)) {
        SDL_Event quit_ev{};
        quit_ev.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit_ev);
    }
}

NativeStatsSnapshot SdlNativeViewer::latest_stats() const {
    std::lock_guard<std::mutex> lock(status_mutex_);
    return cached_snapshot_;
}

void SdlNativeViewer::push_wake_event() noexcept {
    if (!sdl_active_.load(std::memory_order_acquire) || wake_event_type_ == 0U) {
        return;
    }
    if (!wake_posted_.exchange(true, std::memory_order_acq_rel)) {
        SDL_Event ev{};
        ev.type = wake_event_type_;
        if (!SDL_PushEvent(&ev)) {
            wake_posted_.store(false, std::memory_order_release);
        }
    }
}

void SdlNativeViewer::on_session_status(
    std::string_view state,
    std::string_view device_name,
    std::string_view transport,
    std::string_view message) {
    const bool is_wifi = (transport == "wifi");
    wifi_transport_active_.store(is_wifi, std::memory_order_relaxed);
    const std::size_t dropped = frame_pacer_.set_wifi_smoothing(is_wifi);
    for (std::size_t i = 0; i < dropped; ++i) {
        stats_.record_skipped_frame();
    }

    stats_.set_session_meta(state, device_name, transport);
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        status_state_.assign(state);
        if (!device_name.empty() || state == "idle" || state == "disconnected" || state == "reconnecting") {
            status_device_.assign(device_name);
        }
        status_transport_.assign(transport);
        status_message_.assign(message);
    }
    status_dirty_.store(true, std::memory_order_release);
    push_wake_event();
}

void SdlNativeViewer::on_video_format(
    protocol::CodecId codec,
    std::uint32_t width,
    std::uint32_t height) {
    stats_.set_video_codec(protocol::codec_name(codec));
    VideoWorkItem item;
    item.kind = VideoWorkItem::Kind::Format;
    item.codec = codec;
    item.width = width;
    item.height = height;

    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        if (video_stopping_) {
            return;
        }
        video_queue_.push_back(std::move(item));
        stats_.set_video_queue_depth(static_cast<std::uint32_t>(video_queue_.size()));
    }
    video_queue_cv_.notify_one();
}

void SdlNativeViewer::on_video_packet(
    const protocol::MediaPacketHeader& header,
    std::span<const std::byte> payload) {
    if (!header.is_config) {
        stats_.record_ingress_video(payload.size());
    }

    VideoWorkItem item;
    item.kind = VideoWorkItem::Kind::Packet;
    item.pts_us = static_cast<std::int64_t>(header.pts_us);
    item.is_config = header.is_config;
    item.is_keyframe = header.is_keyframe;
    item.payload.assign(payload.begin(), payload.end());

    bool need_reset_request = false;
    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        if (video_stopping_) {
            return;
        }
        if (video_queue_.size() >= kMaxPendingVideoPackets && !header.is_config) {
            // Shed catastrophic pre-decode backlog safely: drop queued non-config packets
            // and wait for a fresh keyframe rather than breaking the H.264 reference chain.
            std::deque<VideoWorkItem> preserved;
            for (auto& existing : video_queue_) {
                if (existing.kind != VideoWorkItem::Kind::Packet || existing.is_config) {
                    preserved.push_back(std::move(existing));
                }
            }
            video_queue_ = std::move(preserved);

            VideoWorkItem gate;
            gate.kind = VideoWorkItem::Kind::QueueOverflowGate;
            video_queue_.push_back(std::move(gate));

            if (!queue_overflow_reset_sent_) {
                queue_overflow_reset_sent_ = true;
                need_reset_request = true;
            }
        }
        if (header.is_keyframe) {
            queue_overflow_reset_sent_ = false;
        }
        video_queue_.push_back(std::move(item));
        stats_.set_video_queue_depth(static_cast<std::uint32_t>(video_queue_.size()));
    }
    video_queue_cv_.notify_one();

    if (need_reset_request && callbacks_.on_request_reset_video) {
        callbacks_.on_request_reset_video();
    }
}

void SdlNativeViewer::on_audio_codec(protocol::CodecId codec) {
    if (codec == protocol::CodecId::Disabled || codec == protocol::CodecId::ConfigError) {
        stats_.set_audio_state(AudioOutputState::Disabled);
        stats_.set_audio_buffered_ms(0);
    }

    AudioWorkItem item;
    item.kind = AudioWorkItem::Kind::Codec;
    item.codec = codec;
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        if (audio_stopping_) {
            return;
        }
        audio_queue_.push_back(std::move(item));
    }
    audio_queue_cv_.notify_one();
}

void SdlNativeViewer::on_audio_packet(
    const protocol::MediaPacketHeader& header,
    std::span<const std::byte> payload) {
    AudioWorkItem item;
    item.kind = AudioWorkItem::Kind::Packet;
    item.pts_us = static_cast<std::int64_t>(header.pts_us);
    item.is_config = header.is_config;
    item.payload.assign(payload.begin(), payload.end());

    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        if (audio_stopping_) {
            return;
        }
        if (!header.is_config && audio_queue_.size() >= kMaxPendingAudioPackets) {
            // Drop oldest non-config audio packet to keep latency tightly bounded.
            for (auto it = audio_queue_.begin(); it != audio_queue_.end(); ++it) {
                if (it->kind == AudioWorkItem::Kind::Packet && !it->is_config) {
                    audio_queue_.erase(it);
                    break;
                }
            }
        }
        audio_queue_.push_back(std::move(item));
    }
    audio_queue_cv_.notify_one();
}

void SdlNativeViewer::on_stream_reset() {
    stats_.reset_stream();
    frame_pacer_.clear();

    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        if (!video_stopping_) {
            video_queue_.clear();
            queue_overflow_reset_sent_ = false;
            VideoWorkItem reset_item;
            reset_item.kind = VideoWorkItem::Kind::Reset;
            video_queue_.push_back(std::move(reset_item));
        }
    }
    video_queue_cv_.notify_one();

    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        if (!audio_stopping_) {
            audio_queue_.clear();
            AudioWorkItem reset_item;
            reset_item.kind = AudioWorkItem::Kind::Reset;
            audio_queue_.push_back(std::move(reset_item));
        }
    }
    audio_queue_cv_.notify_one();
    status_dirty_.store(true, std::memory_order_release);
    push_wake_event();
}

void SdlNativeViewer::video_decode_loop(std::stop_token stop_token) {
    NativeVideoDecoder decoder(config_.hwdec);
    VideoConfigMerger merger;
    std::vector<std::byte> merged_packet;
    std::vector<DecodedVideoFrame> decoded_batch;
    decoded_batch.reserve(4U);

    protocol::CodecId active_codec = protocol::CodecId::Disabled;
    std::uint32_t active_w = 0;
    std::uint32_t active_h = 0;

    while (!stop_token.stop_requested()) {
        VideoWorkItem item;
        {
            std::unique_lock<std::mutex> lock(video_queue_mutex_);
            video_queue_cv_.wait(lock, [&]() {
                return video_stopping_ || stop_token.stop_requested() || !video_queue_.empty();
            });
            if (video_stopping_ || stop_token.stop_requested()) {
                break;
            }
            item = std::move(video_queue_.front());
            video_queue_.pop_front();
            stats_.set_video_queue_depth(static_cast<std::uint32_t>(video_queue_.size()));
        }

        if (item.kind == VideoWorkItem::Kind::QueueOverflowGate) {
            merger.require_keyframe();
            continue;
        }

        if (item.kind == VideoWorkItem::Kind::Reset) {
            merger.reset();
            decoder.close();
            frame_pacer_.clear();
            active_codec = protocol::CodecId::Disabled;
            active_w = 0;
            active_h = 0;
            continue;
        }

        if (item.kind == VideoWorkItem::Kind::Format) {
            if (item.codec == active_codec && item.width == active_w && item.height == active_h && decoder.is_open()) {
                continue;
            }
            std::string err;
            if (!decoder.open(item.codec, item.width, item.height, err)) {
                std::cerr << "[xiascreen-native] Video decoder open failed: " << err << "\n";
                stats_.set_decoder_backend("error");
                continue;
            }
            active_codec = item.codec;
            active_w = item.width;
            active_h = item.height;
            merger.require_keyframe();
            stats_.set_decoder_backend(decoder.active_backend());
            std::cout << "[xiascreen-native] Video decoder active: "
                      << protocol::codec_name(item.codec) << " " << item.width << "x" << item.height
                      << " (" << decoder.active_backend() << ")\n";
            continue;
        }

        if (!merger.prepare(item.is_config, item.is_keyframe, item.payload, merged_packet)) {
            continue;
        }

        if (!decoder.is_open()) {
            // Fallback open if packets arrived before geometry metadata.
            std::string err;
            const auto fallback_codec =
                (active_codec != protocol::CodecId::Disabled) ? active_codec : protocol::CodecId::H264;
            if (!decoder.open(fallback_codec, active_w, active_h, err)) {
                continue;
            }
            stats_.set_decoder_backend(decoder.active_backend());
        }

        decoded_batch.clear();
        const auto t0 = std::chrono::steady_clock::now();
        std::string err;
        const bool ok = decoder.decode_into(merged_packet, item.pts_us, item.is_keyframe, decoded_batch, err);
        const auto elapsed_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0)
                .count());

        if (!ok) {
            std::cerr << "[xiascreen-native] Video decode error: " << err << "\n";
            merger.require_keyframe();
            if (callbacks_.on_request_reset_video) {
                callbacks_.on_request_reset_video();
            }
            continue;
        }

        stats_.set_decoder_backend(decoder.active_backend());

        for (auto& frame : decoded_batch) {
            stats_.record_decoded_frame(elapsed_us);
            const std::int64_t pts_us =
                (frame.pts_us != AV_NOPTS_VALUE) ? frame.pts_us : item.pts_us;
            const std::size_t dropped = frame_pacer_.push(std::move(frame), pts_us);
            for (std::size_t d = 0; d < dropped; ++d) {
                stats_.record_skipped_frame();
            }
            push_wake_event();
        }
    }
}

void SdlNativeViewer::audio_decode_loop(std::stop_token stop_token) {
    NativeAudioDecoder decoder;
    protocol::CodecId active_codec = protocol::CodecId::Opus;
    bool audio_disabled = false;
    std::vector<float> pcm_buf;
    pcm_buf.reserve(4096U);
    auto last_signal_time = std::chrono::steady_clock::time_point{};

    while (!stop_token.stop_requested()) {
        AudioWorkItem item;
        {
            std::unique_lock<std::mutex> lock(audio_queue_mutex_);
            audio_queue_cv_.wait(lock, [&]() {
                return audio_stopping_ || stop_token.stop_requested() || !audio_queue_.empty();
            });
            if (audio_stopping_ || stop_token.stop_requested()) {
                break;
            }
            item = std::move(audio_queue_.front());
            audio_queue_.pop_front();
        }

        if (item.kind == AudioWorkItem::Kind::Reset) {
            decoder.close();
            audio_disabled = false;
            std::lock_guard<std::mutex> slock(audio_stream_mutex_);
            if (audio_stream_) {
                SDL_ClearAudioStream(audio_stream_);
            }
            stats_.set_audio_buffered_ms(0);
            stats_.set_audio_state(AudioOutputState::Waiting);
            continue;
        }

        if (item.kind == AudioWorkItem::Kind::Codec) {
            active_codec = item.codec;
            if (item.codec == protocol::CodecId::Disabled || item.codec == protocol::CodecId::ConfigError) {
                audio_disabled = true;
                decoder.close();
                std::lock_guard<std::mutex> slock(audio_stream_mutex_);
                if (audio_stream_) {
                    SDL_ClearAudioStream(audio_stream_);
                }
                stats_.set_audio_buffered_ms(0);
                stats_.set_audio_state(AudioOutputState::Disabled);
            } else {
                audio_disabled = false;
            }
            continue;
        }

        if (audio_disabled) {
            continue;
        }

        if (item.is_config) {
            std::string err;
            if (!decoder.open(active_codec, item.payload, err)) {
                std::cerr << "[xiascreen-native] Audio decoder open failed: " << err << "\n";
                stats_.set_audio_state(AudioOutputState::Unavailable);
            }
            continue;
        }

        if (!decoder.is_open()) {
            std::string err;
            if (!decoder.open(active_codec, {}, err)) {
                stats_.set_audio_state(AudioOutputState::Unavailable);
                continue;
            }
        }

        bool has_signal = false;
        std::string err;
        if (!decoder.decode(item.payload, item.pts_us, pcm_buf, has_signal, err)) {
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        if (has_signal) {
            last_signal_time = now;
        }

        std::lock_guard<std::mutex> slock(audio_stream_mutex_);
        if (!audio_stream_) {
            stats_.set_audio_state(AudioOutputState::Unavailable);
            continue;
        }

        if (!pcm_buf.empty()) {
            const int queued_bytes = SDL_GetAudioStreamQueued(audio_stream_);
            const int max_queued_ms = wifi_transport_active_.load(std::memory_order_relaxed)
                                          ? std::max(kAudioMaxQueuedMs, static_cast<int>(config_.wifi_buffer_ms) + kAudioMaxQueuedMs)
                                          : kAudioMaxQueuedMs;
            const int max_bytes = max_queued_ms * kAudioBytesPerMs;
            if (queued_bytes > max_bytes) {
                // Clamp audio queue drift so live gameplay audio never falls behind video.
                SDL_ClearAudioStream(audio_stream_);
            }
            const int pcm_bytes = static_cast<int>(pcm_buf.size() * sizeof(float));
            SDL_PutAudioStreamData(audio_stream_, pcm_buf.data(), pcm_bytes);
            const int updated_queued = SDL_GetAudioStreamQueued(audio_stream_);
            const int buffered_ms = updated_queued > 0 ? (updated_queued / kAudioBytesPerMs) : 0;
            stats_.set_audio_buffered_ms(static_cast<std::uint32_t>(buffered_ms));
        }

        if (muted_.load(std::memory_order_relaxed)) {
            stats_.set_audio_state(AudioOutputState::Muted);
        } else if (last_signal_time.time_since_epoch().count() > 0 &&
                   (now - last_signal_time) <= std::chrono::milliseconds{800}) {
            stats_.set_audio_state(AudioOutputState::Playing);
        } else {
            stats_.set_audio_state(AudioOutputState::Quiet);
        }
    }
}

void SdlNativeViewer::set_muted(bool muted) {
    muted_.store(muted, std::memory_order_relaxed);
    std::lock_guard<std::mutex> slock(audio_stream_mutex_);
    if (audio_stream_) {
        SDL_SetAudioStreamGain(audio_stream_, muted ? 0.0f : 1.0f);
    }
    stats_.set_audio_state(muted ? AudioOutputState::Muted : AudioOutputState::Quiet);
}

void SdlNativeViewer::fit_window_to_aspect(SDL_Window* window, int content_w, int content_h) {
    if (!window || content_w <= 0 || content_h <= 0) {
        return;
    }
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    if ((flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) != 0U) {
        return;
    }

    const double sidebar_w =
        show_hud_.load(std::memory_order_relaxed) ? static_cast<double>(kSidebarWidth) : 0.0;
    int target_w = content_w + static_cast<int>(std::lround(sidebar_w));
    int target_h = content_h;

    SDL_Rect usable{};
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (display != 0U && SDL_GetDisplayUsableBounds(display, &usable)) {
        const int max_w = std::max(320, usable.w - 80);
        const int max_h = std::max(240, usable.h - 96);
        const double avail_content_w = std::max(160.0, static_cast<double>(max_w) - sidebar_w);
        const double scale_w = avail_content_w / static_cast<double>(content_w);
        const double scale_h = static_cast<double>(max_h) / static_cast<double>(content_h);
        const double scale = std::min({1.0, scale_w, scale_h});
        target_w = std::max(
            320,
            static_cast<int>(std::lround(static_cast<double>(content_w) * scale + sidebar_w)));
        target_w = std::min(target_w, max_w);
        target_h = std::max(240, static_cast<int>(std::lround(static_cast<double>(content_h) * scale)));
    }

    SDL_SetWindowSize(window, target_w, target_h);
}

bool SdlNativeViewer::upload_frame_to_texture(
    SDL_Renderer* renderer,
    SDL_Window* window,
    const DecodedVideoFrame& frame,
    SDL_Texture*& texture,
    int& tex_w,
    int& tex_h,
    AVPixelFormat& tex_fmt,
    bool& window_sized_once) {
    if (!frame.frame || frame.width <= 0 || frame.height <= 0) {
        return false;
    }

    const AVPixelFormat pix_fmt = frame.format;
    SDL_PixelFormat sdl_fmt = SDL_PIXELFORMAT_UNKNOWN;
    if (pix_fmt == AV_PIX_FMT_NV12) {
        sdl_fmt = SDL_PIXELFORMAT_NV12;
    } else if (pix_fmt == AV_PIX_FMT_YUV420P) {
        sdl_fmt = SDL_PIXELFORMAT_IYUV;
    } else {
        return false;
    }

    const bool dimensions_changed = (tex_w != frame.width || tex_h != frame.height);
    if (!texture || dimensions_changed || tex_fmt != pix_fmt) {
        if (texture) {
            SDL_DestroyTexture(texture);
            texture = nullptr;
        }

        const SDL_PropertiesID props = SDL_CreateProperties();
        if (props == 0U) {
            return false;
        }
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, static_cast<Sint64>(sdl_fmt));
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, frame.width);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, frame.height);
        SDL_SetNumberProperty(
            props,
            SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
            static_cast<Sint64>(to_sdl_colorspace(frame.colorspace, frame.color_range)));

        texture = SDL_CreateTextureWithProperties(renderer, props);
        SDL_DestroyProperties(props);
        if (!texture) {
            std::cerr << "[xiascreen-native] Failed to create SDL texture: " << SDL_GetError() << "\n";
            return false;
        }
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);

        const bool orientation_flipped =
            window_sized_once &&
            ((tex_w > tex_h) != (frame.width > frame.height));

        tex_w = frame.width;
        tex_h = frame.height;
        tex_fmt = pix_fmt;
        current_video_w_ = static_cast<std::uint32_t>(frame.width);
        current_video_h_ = static_cast<std::uint32_t>(frame.height);

        if (!window_sized_once || orientation_flipped) {
            fit_window_to_aspect(window, frame.width, frame.height);
            window_sized_once = true;
        }
    }

    const AVFrame* av = frame.frame.get();
    bool updated = false;
    if (pix_fmt == AV_PIX_FMT_NV12) {
        updated = SDL_UpdateNVTexture(
            texture,
            nullptr,
            av->data[0],
            av->linesize[0],
            av->data[1],
            av->linesize[1]);
    } else {
        updated = SDL_UpdateYUVTexture(
            texture,
            nullptr,
            av->data[0],
            av->linesize[0],
            av->data[1],
            av->linesize[1],
            av->data[2],
            av->linesize[2]);
    }

    return updated;
}

void SdlNativeViewer::handle_sdl_events(
    SDL_Window* window,
    SDL_Renderer* renderer,
    int wait_timeout_ms,
    bool& running,
    bool& needs_redraw) {
    SDL_Event ev{};
    const bool has_event = (wait_timeout_ms <= 0)
                               ? SDL_PollEvent(&ev)
                               : SDL_WaitEventTimeout(&ev, wait_timeout_ms);
    if (!has_event) {
        return;
    }

    do {
        if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            running = false;
            return;
        }
        if (ev.type == wake_event_type_) {
            wake_posted_.store(false, std::memory_order_release);
            continue;
        }

        if (ev.type == SDL_EVENT_WINDOW_RESIZED ||
            ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
            ev.type == SDL_EVENT_WINDOW_EXPOSED) {
            needs_redraw = true;
            continue;
        }

        if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
            const bool alt = (ev.key.mod & SDL_KMOD_ALT) != 0U;
            const bool ctrl = (ev.key.mod & SDL_KMOD_CTRL) != 0U;

            if (alt && callbacks_.on_listener_action) {
                std::size_t action_index = kListenerActions.size();
                switch (ev.key.key) {
                case SDLK_C: action_index = 0; break;
                case SDLK_R: action_index = 1; break;
                case SDLK_K: action_index = 2; break;
                case SDLK_D: action_index = 3; break;
                default: break;
                }
                if (action_index < kListenerActions.size()) {
                    std::string state;
                    {
                        std::lock_guard<std::mutex> lock(status_mutex_);
                        state = status_state_;
                    }
                    if (listener_action_enabled(state, action_index, true)) {
                        callbacks_.on_listener_action(kListenerActions[action_index]);
                    }
                    continue;
                }
            }
            if (ev.key.key == SDLK_F3) {
                show_hud_.store(!show_hud_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                sidebar_cache_valid_ = false;
                needs_redraw = true;
            } else if (ev.key.key == SDLK_F11 || (alt && ev.key.key == SDLK_RETURN)) {
                const bool is_fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0U;
                SDL_SetWindowFullscreen(window, !is_fs);
                needs_redraw = true;
            } else if (ev.key.key == SDLK_M && !ctrl) {
                set_muted(!muted_.load(std::memory_order_relaxed));
                needs_redraw = true;
            } else if (alt && ev.key.key == SDLK_O) {
                const bool next_on = !screen_power_on_.load(std::memory_order_relaxed);
                screen_power_on_.store(next_on, std::memory_order_relaxed);
                if (callbacks_.on_display_power) {
                    callbacks_.on_display_power(next_on);
                }
            } else if (alt && ev.key.key == SDLK_R) {
                if (callbacks_.on_rotate) {
                    callbacks_.on_rotate();
                }
            } else if (alt && ev.key.key == SDLK_Y) {
                if (callbacks_.on_pairing_decision) {
                    callbacks_.on_pairing_decision(true);
                }
            } else if (alt && ev.key.key == SDLK_N) {
                if (callbacks_.on_pairing_decision) {
                    callbacks_.on_pairing_decision(false);
                }
            } else if (alt && ev.key.key == SDLK_W) {
                if (callbacks_.on_switch_wifi) {
                    callbacks_.on_switch_wifi();
                }
            } else if (ctrl && ev.key.key == SDLK_Q) {
                running = false;
                return;
            } else if (ev.key.key == SDLK_ESCAPE && (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0U) {
                SDL_SetWindowFullscreen(window, false);
                needs_redraw = true;
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            int out_w = 0;
            int out_h = 0;
            SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
            const SidebarGeometry sidebar =
                compute_sidebar_geometry(out_w, out_h, show_hud_.load(std::memory_order_relaxed));
            const float mx = ev.button.x;
            const float my = ev.button.y;
            const bool in_sidebar = sidebar.visible && mx >= sidebar.x && mx <= sidebar.x + sidebar.w;

            if (ev.button.button == SDL_BUTTON_LEFT && in_sidebar) {
                if (callbacks_.on_listener_action) {
                    std::string state;
                    {
                        std::lock_guard<std::mutex> lock(status_mutex_);
                        state = status_state_;
                    }
                    const std::array<bool, 4> enabled = listener_control_states(state, true);
                    const int hit = hit_test_listener_controls(sidebar.buttons, enabled, mx, my);
                    if (hit >= 0) {
                        callbacks_.on_listener_action(kListenerActions[static_cast<std::size_t>(hit)]);
                    }
                }
                continue;
            }
            if (ev.button.button == SDL_BUTTON_RIGHT) {
                if (!in_sidebar && callbacks_.on_back) {
                    callbacks_.on_back();
                }
                continue;
            }
            if (ev.button.button == SDL_BUTTON_MIDDLE) {
                if (!in_sidebar && callbacks_.on_keycode) {
                    callbacks_.on_keycode(3); // KEYCODE_HOME
                }
                continue;
            }
            if (ev.button.button == SDL_BUTTON_LEFT && has_drawn_frame_ && current_video_w_ > 0U &&
                current_video_h_ > 0U && sidebar.content_w > 0.0f) {
                const ViewportRect viewport = compute_letterbox_rect(
                    sidebar.content_w,
                    static_cast<float>(out_h),
                    current_video_w_,
                    current_video_h_);
                const auto pt = map_window_to_device(
                    mx,
                    my,
                    viewport,
                    current_video_w_,
                    current_video_h_,
                    false);
                if (pt.has_value() && callbacks_.on_touch) {
                    pointer_down_ = true;
                    callbacks_.on_touch(protocol::TouchEvent{
                        .action = protocol::AndroidMotionAction::Down,
                        .pointer_id = protocol::kPointerIdMouse,
                        .x = pt->x,
                        .y = pt->y,
                        .screen_width = static_cast<std::uint16_t>(current_video_w_),
                        .screen_height = static_cast<std::uint16_t>(current_video_h_),
                        .pressure = 1.0f,
                        .action_button = 1,
                        .buttons = 1,
                    });
                }
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_MOTION && pointer_down_) {
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            int out_w = 0;
            int out_h = 0;
            SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
            const SidebarGeometry sidebar =
                compute_sidebar_geometry(out_w, out_h, show_hud_.load(std::memory_order_relaxed));
            if (sidebar.visible && ev.motion.x >= sidebar.x) {
                continue; // Sidebar is never a touch surface.
            }
            if (!has_drawn_frame_ || current_video_w_ == 0U || current_video_h_ == 0U ||
                sidebar.content_w <= 0.0f) {
                continue;
            }
            const ViewportRect viewport = compute_letterbox_rect(
                sidebar.content_w,
                static_cast<float>(out_h),
                current_video_w_,
                current_video_h_);
            const auto pt = map_window_to_device(
                ev.motion.x,
                ev.motion.y,
                viewport,
                current_video_w_,
                current_video_h_,
                true);
            if (pt.has_value() && callbacks_.on_touch) {
                callbacks_.on_touch(protocol::TouchEvent{
                    .action = protocol::AndroidMotionAction::Move,
                    .pointer_id = protocol::kPointerIdMouse,
                    .x = pt->x,
                    .y = pt->y,
                    .screen_width = static_cast<std::uint16_t>(current_video_w_),
                    .screen_height = static_cast<std::uint16_t>(current_video_h_),
                    .pressure = 1.0f,
                    .action_button = 0,
                    .buttons = 1,
                });
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT && pointer_down_) {
            pointer_down_ = false;
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            int out_w = 0;
            int out_h = 0;
            SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
            const SidebarGeometry sidebar =
                compute_sidebar_geometry(out_w, out_h, show_hud_.load(std::memory_order_relaxed));
            // Complete a drag started on the video even if it ended over the sidebar.
            // map_window_to_device clamps the release to the video edge below.
            if (!has_drawn_frame_ || current_video_w_ == 0U || current_video_h_ == 0U ||
                sidebar.content_w <= 0.0f) {
                continue;
            }
            const ViewportRect viewport = compute_letterbox_rect(
                sidebar.content_w,
                static_cast<float>(out_h),
                current_video_w_,
                current_video_h_);
            const auto pt = map_window_to_device(
                ev.button.x,
                ev.button.y,
                viewport,
                current_video_w_,
                current_video_h_,
                true);
            if (pt.has_value() && callbacks_.on_touch) {
                callbacks_.on_touch(protocol::TouchEvent{
                    .action = protocol::AndroidMotionAction::Up,
                    .pointer_id = protocol::kPointerIdMouse,
                    .x = pt->x,
                    .y = pt->y,
                    .screen_width = static_cast<std::uint16_t>(current_video_w_),
                    .screen_height = static_cast<std::uint16_t>(current_video_h_),
                    .pressure = 0.0f,
                    .action_button = 1,
                    .buttons = 0,
                });
            }
            continue;
        }

        if (ev.type == SDL_EVENT_MOUSE_WHEEL && has_drawn_frame_ && current_video_w_ > 0U &&
            current_video_h_ > 0U) {
            SDL_ConvertEventToRenderCoordinates(renderer, &ev);
            int out_w = 0;
            int out_h = 0;
            SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
            const SidebarGeometry sidebar =
                compute_sidebar_geometry(out_w, out_h, show_hud_.load(std::memory_order_relaxed));
            if (sidebar.visible && ev.wheel.mouse_x >= sidebar.x) {
                continue; // No phone scroll from sidebar.
            }
            if (sidebar.content_w <= 0.0f) {
                continue;
            }
            const ViewportRect viewport = compute_letterbox_rect(
                sidebar.content_w,
                static_cast<float>(out_h),
                current_video_w_,
                current_video_h_);
            const auto pt = map_window_to_device(
                ev.wheel.mouse_x,
                ev.wheel.mouse_y,
                viewport,
                current_video_w_,
                current_video_h_,
                false);
            if (pt.has_value() && callbacks_.on_scroll) {
                const float sign = (ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? -1.0f : 1.0f;
                callbacks_.on_scroll(protocol::ScrollEvent{
                    .x = pt->x,
                    .y = pt->y,
                    .screen_width = static_cast<std::uint16_t>(current_video_w_),
                    .screen_height = static_cast<std::uint16_t>(current_video_h_),
                    .h_scroll = std::clamp(ev.wheel.x * sign, -16.0f, 16.0f),
                    .v_scroll = std::clamp(ev.wheel.y * sign, -16.0f, 16.0f),
                    .buttons = 0,
                });
            }
        }
    } while (SDL_PollEvent(&ev));
}

void SdlNativeViewer::render_scene(
    SDL_Renderer* renderer,
    SDL_Texture* texture,
    int tex_w,
    int tex_h) {
    int out_w = 0;
    int out_h = 0;
    SDL_GetRenderOutputSize(renderer, &out_w, &out_h);

    const bool show_sidebar = show_hud_.load(std::memory_order_relaxed);
    const SidebarGeometry geom = compute_sidebar_geometry(out_w, out_h, show_sidebar);

    // Main canvas stays pure black and empty on standby; all info lives in the right sidebar.
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);

    if (texture && tex_w > 0 && tex_h > 0 && has_drawn_frame_ && geom.content_w > 0.0f && out_h > 0) {
        last_dst_rect_ = compute_letterbox_rect(
            geom.content_w,
            static_cast<float>(out_h),
            static_cast<std::uint32_t>(tex_w),
            static_cast<std::uint32_t>(tex_h));
        const SDL_FRect dst{last_dst_rect_.x, last_dst_rect_.y, last_dst_rect_.w, last_dst_rect_.h};
        SDL_RenderTexture(renderer, texture, nullptr, &dst);
    } else {
        last_dst_rect_ = {};
    }

    if (geom.visible && geom.w > 0.0f && out_h > 0) {
        const int cache_w = std::max(1, static_cast<int>(std::lround(geom.w)));
        const int cache_h = std::max(1, out_h);
        const bool dimensions_changed =
            sidebar_cache_ == nullptr || sidebar_cache_w_ != cache_w || sidebar_cache_h_ != cache_h;
        const SDL_FRect dst{geom.x, 0.0f, geom.w, static_cast<float>(out_h)};

        if (!dimensions_changed && sidebar_cache_valid_ && sidebar_cache_live_ == has_drawn_frame_) {
            SDL_RenderTexture(renderer, sidebar_cache_, nullptr, &dst);
            SDL_RenderPresent(renderer);
            return;
        }

        SidebarModel model;
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            model.state = status_state_;
            model.device = status_device_;
            model.transport = status_transport_;
            model.message = status_message_;
            model.snap = cached_snapshot_;
        }
        model.live = has_drawn_frame_;
        model.has_listener = callbacks_.on_listener_action != nullptr;
        model.smoothing_active = frame_pacer_.is_smoothing_active();
        model.wifi_buffer_ms = config_.wifi_buffer_ms;

        if (sidebar_cache_usable_) {
            if (dimensions_changed) {
                if (sidebar_cache_) {
                    SDL_DestroyTexture(sidebar_cache_);
                    sidebar_cache_ = nullptr;
                }
                sidebar_cache_ = SDL_CreateTexture(
                    renderer,
                    SDL_PIXELFORMAT_ARGB8888,
                    SDL_TEXTUREACCESS_TARGET,
                    cache_w,
                    cache_h);
                sidebar_cache_w_ = cache_w;
                sidebar_cache_h_ = cache_h;
                sidebar_cache_valid_ = false;
            }
            bool cached = false;
            if (sidebar_cache_) {
                (void)SDL_SetTextureBlendMode(sidebar_cache_, SDL_BLENDMODE_NONE);
                if (SDL_SetRenderTarget(renderer, sidebar_cache_)) {
                    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderScale(renderer, 1.0f, 1.0f);
                    SDL_SetRenderDrawColor(renderer, kColSidebarBg.r, kColSidebarBg.g, kColSidebarBg.b, 255);
                    SDL_RenderClear(renderer);
                    draw_sidebar_content(renderer, 0.0f, geom.w, static_cast<float>(out_h), model);
                    SDL_SetRenderTarget(renderer, nullptr);
                    cached = true;
                }
            }
            if (cached) {
                sidebar_cache_valid_ = true;
                sidebar_cache_live_ = has_drawn_frame_;
                SDL_RenderTexture(renderer, sidebar_cache_, nullptr, &dst);
            } else {
                if (sidebar_cache_) {
                    SDL_DestroyTexture(sidebar_cache_);
                    sidebar_cache_ = nullptr;
                    sidebar_cache_w_ = 0;
                    sidebar_cache_h_ = 0;
                }
                sidebar_cache_usable_ = false;
                sidebar_cache_valid_ = false;
            }
        }
        if (!sidebar_cache_usable_) {
            SDL_Rect clip{
                static_cast<int>(std::lround(geom.x)),
                0,
                static_cast<int>(std::lround(geom.w)),
                out_h,
            };
            SDL_SetRenderClipRect(renderer, &clip);
            draw_sidebar_content(renderer, geom.x, geom.w, static_cast<float>(out_h), model);
            SDL_SetRenderClipRect(renderer, nullptr);
        }
    }

    SDL_RenderPresent(renderer);
}

bool SdlNativeViewer::run(std::string& error_out) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        error_out = std::string("SDL_Init failed: ") + SDL_GetError();
        return false;
    }

    struct SdlQuitGuard {
        ~SdlQuitGuard() { SDL_Quit(); }
    } quit_guard;

    wake_event_type_ = SDL_RegisterEvents(1);
    if (wake_event_type_ == 0U) {
        error_out = std::string("SDL_RegisterEvents failed: ") + SDL_GetError();
        return false;
    }

    std::unique_ptr<SDL_Window, SdlWindowDeleter> window(
        SDL_CreateWindow(
            config_.title.c_str(),
            1280,
            720,
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY));
    if (!window) {
        error_out = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
        return false;
    }

    SDL_SetWindowMinimumSize(window.get(), 480, 240);
    std::unique_ptr<SDL_Renderer, SdlRendererDeleter> renderer(
        SDL_CreateRenderer(window.get(), nullptr));
    if (!renderer) {
        error_out = std::string("SDL_CreateRenderer failed: ") + SDL_GetError();
        return false;
    }

    (void)SDL_SetRenderVSync(renderer.get(), config_.vsync);
    const char* rname = SDL_GetRendererName(renderer.get());
    stats_.set_renderer_name(rname ? rname : "sdl3");

    std::cout << "[xiascreen-native] SDL3 renderer: " << (rname ? rname : "unknown")
              << " (vsync=" << config_.vsync << ", hwdec=" << to_string(config_.hwdec)
              << ", wifi-buffer=" << config_.wifi_buffer_ms << "ms)\n";

    // Open native low-latency 48 kHz stereo F32 playback stream (no browser autoplay restrictions).
    const SDL_AudioSpec audio_spec{
        .format = SDL_AUDIO_F32,
        .channels = NativeAudioDecoder::kOutputChannels,
        .freq = NativeAudioDecoder::kOutputSampleRate,
    };
    std::unique_ptr<SDL_AudioStream, SdlAudioStreamDeleter> audio_stream_owner(
        SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &audio_spec, nullptr, nullptr));
    if (audio_stream_owner) {
        (void)SDL_ResumeAudioStreamDevice(audio_stream_owner.get());
        std::lock_guard<std::mutex> slock(audio_stream_mutex_);
        audio_stream_ = audio_stream_owner.get();
    } else {
        std::cerr << "[xiascreen-native] Audio output unavailable: " << SDL_GetError() << "\n";
        stats_.set_audio_state(AudioOutputState::Unavailable);
    }

    {
        std::lock_guard<std::mutex> vlock(video_queue_mutex_);
        video_stopping_ = false;
    }
    {
        std::lock_guard<std::mutex> alock(audio_queue_mutex_);
        audio_stopping_ = false;
    }
    sdl_active_.store(true, std::memory_order_release);

    video_thread_ = std::jthread([this](std::stop_token st) { video_decode_loop(st); });
    audio_thread_ = std::jthread([this](std::stop_token st) { audio_decode_loop(st); });

    SDL_Texture* video_texture = nullptr;
    int tex_w = 0;
    int tex_h = 0;
    AVPixelFormat tex_fmt = AV_PIX_FMT_NONE;
    bool window_sized_once = false;
    auto last_stats_tick = std::chrono::steady_clock::now();

    // Draw initial standby frame immediately.
    render_scene(renderer.get(), nullptr, 0, 0);

    bool running = !quit_requested_.load(std::memory_order_acquire);
    while (running && !quit_requested_.load(std::memory_order_acquire)) {
        const auto loop_now = std::chrono::steady_clock::now();
        int wait_timeout_ms = 16;
        if (const auto next_due = frame_pacer_.next_present_time(); next_due.has_value()) {
            const auto rem_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    *next_due - loop_now)
                                    .count();
            if (rem_us <= 1500) {
                wait_timeout_ms = 0;
            } else {
                wait_timeout_ms =
                    static_cast<int>(std::clamp<std::int64_t>((rem_us - 1000) / 1000, 1, 16));
            }
        }

        bool needs_redraw = false;
        const bool status_changed = status_dirty_.exchange(false, std::memory_order_acq_rel);
        if (status_changed) {
            sidebar_cache_valid_ = false;
            if (show_hud_.load(std::memory_order_relaxed)) {
                needs_redraw = true;
            }
        }
        handle_sdl_events(window.get(), renderer.get(), wait_timeout_ms, running, needs_redraw);
        if (!running || quit_requested_.load(std::memory_order_acquire)) {
            break;
        }

        if (const auto due_after = frame_pacer_.next_present_time(); due_after.has_value()) {
            const auto after_now = std::chrono::steady_clock::now();
            const auto rem_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    *due_after - after_now)
                                    .count();
            if (rem_us > 0 && rem_us <= 2000) {
                platform::sleep_precise(std::chrono::microseconds{rem_us});
            }
        }

        // Check if session went idle/reconnecting after drawing frames -> clear stale frame cleanly.
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            if (has_drawn_frame_ && (status_state_ == "idle" || status_state_ == "reconnecting" ||
                                     status_state_ == "disconnected" || status_state_ == "error")) {
                has_drawn_frame_ = false;
                pointer_down_ = false;
                needs_redraw = true;
            }
        }

        DecodedVideoFrame latest_frame;
        if (frame_pacer_.try_pop_ready(std::chrono::steady_clock::now(), latest_frame)) {
            if (upload_frame_to_texture(
                    renderer.get(),
                    window.get(),
                    latest_frame,
                    video_texture,
                    tex_w,
                    tex_h,
                    tex_fmt,
                    window_sized_once)) {
                has_drawn_frame_ = true;
                stats_.record_displayed_frame(
                    static_cast<std::uint32_t>(latest_frame.width),
                    static_cast<std::uint32_t>(latest_frame.height));
                needs_redraw = true;
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - last_stats_tick >= std::chrono::milliseconds{500}) {
            last_stats_tick = now;
            const auto snap = stats_.sample(now);
            {
                std::lock_guard<std::mutex> lock(status_mutex_);
                cached_snapshot_ = snap;
            }
            sidebar_cache_valid_ = false;
            if (show_hud_.load(std::memory_order_relaxed)) {
                needs_redraw = true;
            }
        }

        if (needs_redraw) {
            render_scene(renderer.get(), video_texture, tex_w, tex_h);
        }
    }

    // Teardown order: stop wake events, join worker threads before destroying SDL resources.
    sdl_active_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(video_queue_mutex_);
        video_stopping_ = true;
    }
    video_queue_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex_);
        audio_stopping_ = true;
    }
    audio_queue_cv_.notify_all();

    if (video_thread_.joinable()) {
        video_thread_.request_stop();
        video_thread_.join();
    }
    if (audio_thread_.joinable()) {
        audio_thread_.request_stop();
        audio_thread_.join();
    }

    {
        std::lock_guard<std::mutex> slock(audio_stream_mutex_);
        audio_stream_ = nullptr;
    }
    frame_pacer_.clear();
    if (video_texture) {
        SDL_DestroyTexture(video_texture);
    }
    if (sidebar_cache_) {
        SDL_DestroyTexture(sidebar_cache_);
        sidebar_cache_ = nullptr;
        sidebar_cache_w_ = 0;
        sidebar_cache_h_ = 0;
        sidebar_cache_valid_ = false;
    }
    return true;
}

} // namespace works::dreamteam::xiascreen::native
