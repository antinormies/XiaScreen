#include "adb/adb_client.hpp"

#include <gtest/gtest.h>

namespace works::dreamteam::xiascreen::adb {
namespace {

TEST(AdbParserTest, UsesDefaultPortOnlyForAnAbsentOverride) {
    EXPECT_EQ(parse_adb_server_port(std::nullopt), 5037U);
    EXPECT_EQ(parse_adb_server_port("5039"), 5039U);
    EXPECT_EQ(parse_adb_server_port("1"), 1U);
    EXPECT_EQ(parse_adb_server_port("65535"), 65535U);
}

TEST(AdbParserTest, RejectsMalformedAndOutOfRangePortOverrides) {
    for (const std::string_view value : {
             "", "0", "65536", "9999999999999999999999999", "+5039", "-1", "5039x",
             " 5039", "5039 ", "05039", "0x13af",
         }) {
        EXPECT_EQ(parse_adb_server_port(value), std::nullopt) << value;
    }
}

TEST(AdbParserTest, ParsesTrackDevicesAndPrefersUsbOverTcp) {
    const std::string payload =
        "192.168.1.44:5555\tdevice\n"
        "1154137425005666\tdevice\n"
        "ABC999\tunauthorized\n";

    const auto devices = parse_track_devices_payload(payload);
    ASSERT_EQ(devices.size(), 3U);
    EXPECT_TRUE(devices[0].is_tcp);
    EXPECT_FALSE(devices[1].is_tcp);
    EXPECT_EQ(devices[2].state, "unauthorized");

    const auto preferred = select_preferred_device(devices);
    ASSERT_TRUE(preferred.has_value());
    EXPECT_EQ(preferred->serial, "1154137425005666");
    EXPECT_FALSE(preferred->is_tcp);
}

TEST(AdbParserTest, FallsBackToTcpDeviceWhenNoUsbPresent) {
    const auto devices = parse_track_devices_payload("192.168.1.44:5555\tdevice\n");
    const auto preferred = select_preferred_device(devices);
    ASSERT_TRUE(preferred.has_value());
    EXPECT_EQ(preferred->serial, "192.168.1.44:5555");
    EXPECT_TRUE(preferred->is_tcp);
}

TEST(AdbParserTest, ExtractsIpv4FromIpRouteAndAddrShow) {
    const std::string route = "192.168.50.0/24 dev wlan0 proto kernel scope link src 192.168.50.107\n";
    EXPECT_EQ(parse_ipv4_from_ip_output(route), "192.168.50.107");

    const std::string addr = "24: wlan0    inet 10.0.0.42/24 brd 10.0.0.255 scope global wlan0\n";
    EXPECT_EQ(parse_ipv4_from_ip_output(addr), "10.0.0.42");
}

} // namespace
} // namespace works::dreamteam::xiascreen::adb
