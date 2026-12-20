#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::protocol {

enum class ControlMessageType : std::uint8_t {
    InjectKeycode = 0,
    InjectText = 1,
    InjectTouchEvent = 2,
    InjectScrollEvent = 3,
    BackOrScreenOn = 4,
    ExpandNotificationPanel = 5,
    ExpandSettingsPanel = 6,
    CollapsePanels = 7,
    GetClipboard = 8,
    SetClipboard = 9,
    SetDisplayPower = 10,
    RotateDevice = 11,
    UhidCreate = 12,
    UhidInput = 13,
    UhidDestroy = 14,
    OpenHardKeyboardSettings = 15,
    StartApp = 16,
    ResetVideo = 17,
    CameraSetTorch = 18,
    CameraZoomIn = 19,
    CameraZoomOut = 20,
    ResizeDisplay = 21,
    ScanFile = 22,
};

enum class AndroidMotionAction : std::uint8_t {
    Down = 0,
    Up = 1,
    Move = 2,
    Cancel = 3,
};

enum class AndroidKeyAction : std::uint8_t {
    Down = 0,
    Up = 1,
};

inline constexpr std::uint64_t kPointerIdMouse = 0xFFFFFFFFFFFFFFFFULL;
inline constexpr std::uint64_t kPointerIdGenericFinger = 0xFFFFFFFFFFFFFFFEULL;
inline constexpr std::size_t kInjectTextMaxBytes = 300;

struct TouchEvent {
    AndroidMotionAction action = AndroidMotionAction::Down;
    std::uint64_t pointer_id = kPointerIdGenericFinger;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint16_t screen_width = 0;
    std::uint16_t screen_height = 0;
    float pressure = 1.0f;
    std::int32_t action_button = 0;
    std::int32_t buttons = 0;
};

struct ScrollEvent {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint16_t screen_width = 0;
    std::uint16_t screen_height = 0;
    float h_scroll = 0.0f; // Range [-16, 16]
    float v_scroll = 0.0f; // Range [-16, 16]
    std::int32_t buttons = 0;
};

struct KeycodeEvent {
    AndroidKeyAction action = AndroidKeyAction::Down;
    std::int32_t keycode = 0;
    std::int32_t repeat = 0;
    std::int32_t meta_state = 0;
};

[[nodiscard]] std::uint16_t float_to_u16_fixed_point(float value) noexcept;
[[nodiscard]] std::int16_t float_to_i16_fixed_point(float value) noexcept;

[[nodiscard]] std::array<std::byte, 32> encode_touch_event(const TouchEvent& event) noexcept;
[[nodiscard]] std::array<std::byte, 21> encode_scroll_event(const ScrollEvent& event) noexcept;
[[nodiscard]] std::array<std::byte, 14> encode_keycode_event(const KeycodeEvent& event) noexcept;
[[nodiscard]] std::array<std::byte, 2> encode_back_or_screen_on(AndroidKeyAction action) noexcept;
[[nodiscard]] std::array<std::byte, 2> encode_set_display_power(bool on) noexcept;
[[nodiscard]] std::array<std::byte, 5> encode_resize_display(std::uint16_t width, std::uint16_t height) noexcept;
[[nodiscard]] std::array<std::byte, 1> encode_empty_control(ControlMessageType type) noexcept;
[[nodiscard]] std::vector<std::byte> encode_inject_text(std::string_view utf8_text);

} // namespace works::dreamteam::xiascreen::protocol
