#include "xiascreen/protocol/control_codec.hpp"
#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <gtest/gtest.h>

#include <string>

namespace works::dreamteam::xiascreen::protocol {
namespace {

TEST(ControlCodecTest, TouchEventMatchesScrcpyWireLayout) {
    const auto bytes = encode_touch_event(TouchEvent{
        .action = AndroidMotionAction::Down,
        .pointer_id = kPointerIdMouse,
        .x = 960,
        .y = 540,
        .screen_width = 1920,
        .screen_height = 1080,
        .pressure = 1.0f,
        .action_button = 1,
        .buttons = 1,
    });

    ASSERT_EQ(bytes.size(), 32U);
    EXPECT_EQ(std::to_integer<std::uint8_t>(bytes[0]), 2U); // TYPE_INJECT_TOUCH_EVENT
    EXPECT_EQ(std::to_integer<std::uint8_t>(bytes[1]), 0U); // ACTION_DOWN
    EXPECT_EQ(read_be64(std::span<const std::byte, 8>{bytes.data() + 2, 8}), kPointerIdMouse);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{bytes.data() + 10, 4}), 960U);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{bytes.data() + 14, 4}), 540U);
    EXPECT_EQ(read_be16(std::span<const std::byte, 2>{bytes.data() + 18, 2}), 1920U);
    EXPECT_EQ(read_be16(std::span<const std::byte, 2>{bytes.data() + 20, 2}), 1080U);
    EXPECT_EQ(read_be16(std::span<const std::byte, 2>{bytes.data() + 22, 2}), 0xFFFFU);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{bytes.data() + 24, 4}), 1U);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{bytes.data() + 28, 4}), 1U);
}

TEST(ControlCodecTest, ScrollEventEncodesSignedFixedPointWithinRange) {
    const auto bytes = encode_scroll_event(ScrollEvent{
        .x = 500,
        .y = 300,
        .screen_width = 1920,
        .screen_height = 1080,
        .h_scroll = -16.0f,
        .v_scroll = 16.0f,
        .buttons = 0,
    });

    ASSERT_EQ(bytes.size(), 21U);
    EXPECT_EQ(std::to_integer<std::uint8_t>(bytes[0]), 3U); // TYPE_INJECT_SCROLL_EVENT
    const auto h = static_cast<std::int16_t>(read_be16(std::span<const std::byte, 2>{bytes.data() + 13, 2}));
    const auto v = static_cast<std::int16_t>(read_be16(std::span<const std::byte, 2>{bytes.data() + 15, 2}));
    EXPECT_EQ(h, -32768);
    EXPECT_EQ(v, 32767);
}

TEST(ControlCodecTest, InjectTextClampsToScrcpyLimit) {
    const std::string long_text(500U, 'x');
    const auto bytes = encode_inject_text(long_text);
    ASSERT_EQ(bytes.size(), 5U + kInjectTextMaxBytes);
    EXPECT_EQ(std::to_integer<std::uint8_t>(bytes[0]), 1U);
    EXPECT_EQ(read_be32(std::span<const std::byte, 4>{bytes.data() + 1, 4}), kInjectTextMaxBytes);
}

TEST(ControlCodecTest, DisplayPowerAndResizeEncodeCorrectly) {
    const auto power_off = encode_set_display_power(false);
    EXPECT_EQ(std::to_integer<std::uint8_t>(power_off[0]), 10U);
    EXPECT_EQ(std::to_integer<std::uint8_t>(power_off[1]), 0U);

    const auto resize = encode_resize_display(1920, 1080);
    EXPECT_EQ(std::to_integer<std::uint8_t>(resize[0]), 21U);
    EXPECT_EQ(read_be16(std::span<const std::byte, 2>{resize.data() + 1, 2}), 1920U);
    EXPECT_EQ(read_be16(std::span<const std::byte, 2>{resize.data() + 3, 2}), 1080U);
}

} // namespace
} // namespace works::dreamteam::xiascreen::protocol
