#include "session/stream_controls.hpp"

#include <gtest/gtest.h>

namespace works::dreamteam::xiascreen::session {
namespace {

TEST(StreamControlsTest, NativeAndHdPreserveTallDisplayAndRateIsIndependent) {
    const auto display = parse_display_info(
        "Physical size: 1080x2436\r\nsupportedModes [{id=1, fps=120.00001}, {id=2, fps=60.0}]");
    StreamControls controls(display, false, {});
    EXPECT_TRUE(controls.allows({"native", 120}));
    EXPECT_FALSE(controls.allows({"1440", 60}));
    EXPECT_FALSE(controls.allows({"2160", 30}));
    EXPECT_FALSE(controls.allows({"720", 144}));
    EXPECT_EQ(controls.configure({}, {"720", 90}).max_size, 1624U);
    EXPECT_EQ(controls.configure({}, {"native", 24}).max_size, 0U);
    EXPECT_EQ(controls.configure({}, {"native", 24}).max_fps, 24U);
    EXPECT_EQ(controls.configure({}, {"1080", 30}).max_size, 2436U);
    EXPECT_EQ(controls.configure({}, {"auto", 30}).max_size, 1920U);
    EXPECT_EQ(controls.configure({}, {"720", 0}).max_fps, 60U);
    EXPECT_TRUE(controls.matches({"native", 30}, 2432, 1080));
    EXPECT_FALSE(controls.matches({"native", 30}, 1920, 852));
}

TEST(StreamControlsTest, EnforcesTransportSourceAndCommandLimits) {
    const DisplayInfo display{3840, 2160, {60, 144, 165}};
    StreamControls usb(display, false, {});
    StreamControls wifi(display, true, {});
    EXPECT_TRUE(usb.allows({"2160", 165}));
    EXPECT_TRUE(usb.allows({"native", 165}));
    EXPECT_TRUE(usb.allows({"1440", 144}));
    EXPECT_FALSE(wifi.allows({"2160", 60}));
    EXPECT_FALSE(wifi.allows({"native", 60})); // 4K native cannot bypass the USB-only 4K rule over Wi-Fi.
    EXPECT_TRUE(wifi.allows({"1440", 30})); // Android applies the current radio limits.
    EXPECT_TRUE(wifi.allows({"360", 24}));
    EXPECT_TRUE(wifi.allows({"480", 30}));
    EXPECT_TRUE(wifi.allows({"1080", 60}));
    EXPECT_FALSE(usb.allows({"1440", 240}));
    EXPECT_FALSE(usb.allows({"1081", 30}));
    StreamOptions options;
    options.max_fps = 30;
    options.max_size = 1920;
    StreamControls limited(display, false, options);
    EXPECT_TRUE(limited.allows({"1080", 30}));
    EXPECT_FALSE(limited.allows({"native", 24}));
    EXPECT_FALSE(limited.allows({"720", 60}));
}

TEST(StreamControlsTest, HonorsOverridesAndUnknownCapabilities) {
    const auto display = parse_display_info(
        "Physical size: 1440x3200\nOverride size: 720x1600\nsupportedModes [{fps=59.94}]");
    StreamControls controls(display, false, {});
    EXPECT_TRUE(controls.allows({"720", 60}));
    EXPECT_FALSE(controls.allows({"1080", 30}));
    EXPECT_FALSE(controls.allows({"720", 90}));
    EXPECT_EQ(parse_display_info("unavailable").width, 0U);
    EXPECT_FALSE(StreamControls({}, false, {}).allows({"native", 0}));
    EXPECT_FALSE(parse_stream_choice("720", "30x"));
    EXPECT_FALSE(parse_stream_choice("1440", "030"));
    EXPECT_FALSE(parse_stream_choice("high", "60"));
    EXPECT_TRUE(parse_stream_choice("auto", "0"));
}

} // namespace
} // namespace works::dreamteam::xiascreen::session
