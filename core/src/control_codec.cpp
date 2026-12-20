#include "xiascreen/protocol/control_codec.hpp"
#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace works::dreamteam::xiascreen::protocol {

std::uint16_t float_to_u16_fixed_point(float value) noexcept {
    if (!(value > 0.0f)) {
        return 0U;
    }
    if (value >= 1.0f) {
        return 0xFFFFU;
    }
    const auto scaled = static_cast<std::uint32_t>(value * 65536.0f);
    return static_cast<std::uint16_t>(std::min<std::uint32_t>(scaled, 0xFFFFU));
}

std::int16_t float_to_i16_fixed_point(float value) noexcept {
    if (std::isnan(value)) {
        return 0;
    }
    const float clamped = std::clamp(value, -1.0f, 1.0f);
    if (clamped >= 1.0f) {
        return 0x7FFF;
    }
    if (clamped <= -1.0f) {
        return static_cast<std::int16_t>(-32768);
    }
    const auto scaled = static_cast<std::int32_t>(clamped * 32768.0f);
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(scaled, -32768, 32767));
}

std::array<std::byte, 32> encode_touch_event(const TouchEvent& event) noexcept {
    std::array<std::byte, 32> out{};
    out[0] = static_cast<std::byte>(ControlMessageType::InjectTouchEvent);
    out[1] = static_cast<std::byte>(event.action);
    write_be64(std::span<std::byte, 8>{out.data() + 2, 8}, event.pointer_id);
    write_be32(std::span<std::byte, 4>{out.data() + 10, 4}, static_cast<std::uint32_t>(event.x));
    write_be32(std::span<std::byte, 4>{out.data() + 14, 4}, static_cast<std::uint32_t>(event.y));
    write_be16(std::span<std::byte, 2>{out.data() + 18, 2}, event.screen_width);
    write_be16(std::span<std::byte, 2>{out.data() + 20, 2}, event.screen_height);
    write_be16(std::span<std::byte, 2>{out.data() + 22, 2}, float_to_u16_fixed_point(event.pressure));
    write_be32(std::span<std::byte, 4>{out.data() + 24, 4}, static_cast<std::uint32_t>(event.action_button));
    write_be32(std::span<std::byte, 4>{out.data() + 28, 4}, static_cast<std::uint32_t>(event.buttons));
    return out;
}

std::array<std::byte, 21> encode_scroll_event(const ScrollEvent& event) noexcept {
    std::array<std::byte, 21> out{};
    out[0] = static_cast<std::byte>(ControlMessageType::InjectScrollEvent);
    write_be32(std::span<std::byte, 4>{out.data() + 1, 4}, static_cast<std::uint32_t>(event.x));
    write_be32(std::span<std::byte, 4>{out.data() + 5, 4}, static_cast<std::uint32_t>(event.y));
    write_be16(std::span<std::byte, 2>{out.data() + 9, 2}, event.screen_width);
    write_be16(std::span<std::byte, 2>{out.data() + 11, 2}, event.screen_height);
    const auto h_fixed = float_to_i16_fixed_point(event.h_scroll / 16.0f);
    const auto v_fixed = float_to_i16_fixed_point(event.v_scroll / 16.0f);
    write_be16(std::span<std::byte, 2>{out.data() + 13, 2}, static_cast<std::uint16_t>(h_fixed));
    write_be16(std::span<std::byte, 2>{out.data() + 15, 2}, static_cast<std::uint16_t>(v_fixed));
    write_be32(std::span<std::byte, 4>{out.data() + 17, 4}, static_cast<std::uint32_t>(event.buttons));
    return out;
}

std::array<std::byte, 14> encode_keycode_event(const KeycodeEvent& event) noexcept {
    std::array<std::byte, 14> out{};
    out[0] = static_cast<std::byte>(ControlMessageType::InjectKeycode);
    out[1] = static_cast<std::byte>(event.action);
    write_be32(std::span<std::byte, 4>{out.data() + 2, 4}, static_cast<std::uint32_t>(event.keycode));
    write_be32(std::span<std::byte, 4>{out.data() + 6, 4}, static_cast<std::uint32_t>(event.repeat));
    write_be32(std::span<std::byte, 4>{out.data() + 10, 4}, static_cast<std::uint32_t>(event.meta_state));
    return out;
}

std::array<std::byte, 2> encode_back_or_screen_on(AndroidKeyAction action) noexcept {
    return {
        static_cast<std::byte>(ControlMessageType::BackOrScreenOn),
        static_cast<std::byte>(action),
    };
}

std::array<std::byte, 2> encode_set_display_power(bool on) noexcept {
    return {
        static_cast<std::byte>(ControlMessageType::SetDisplayPower),
        static_cast<std::byte>(on ? 1U : 0U),
    };
}

std::array<std::byte, 5> encode_resize_display(std::uint16_t width, std::uint16_t height) noexcept {
    std::array<std::byte, 5> out{};
    out[0] = static_cast<std::byte>(ControlMessageType::ResizeDisplay);
    write_be16(std::span<std::byte, 2>{out.data() + 1, 2}, width);
    write_be16(std::span<std::byte, 2>{out.data() + 3, 2}, height);
    return out;
}

std::array<std::byte, 1> encode_empty_control(ControlMessageType type) noexcept {
    return {static_cast<std::byte>(type)};
}

std::vector<std::byte> encode_inject_text(std::string_view utf8_text) {
    const std::size_t len = std::min(utf8_text.size(), kInjectTextMaxBytes);
    std::vector<std::byte> out(5U + len);
    out[0] = static_cast<std::byte>(ControlMessageType::InjectText);
    write_be32(std::span<std::byte, 4>{out.data() + 1, 4}, static_cast<std::uint32_t>(len));
    if (len > 0) {
        std::memcpy(out.data() + 5, utf8_text.data(), len);
    }
    return out;
}

} // namespace works::dreamteam::xiascreen::protocol
