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

TEST(AdbParserTest, PrefersTcpDeviceWhenWirelessPreferred) {
    const auto devices = parse_track_devices_payload(
        "1154137425005666\tdevice\n"
        "192.168.1.44:5555\tdevice\n");
    const auto preferred = select_preferred_device(devices, true);
    ASSERT_TRUE(preferred.has_value());
    EXPECT_EQ(preferred->serial, "192.168.1.44:5555");
    EXPECT_TRUE(preferred->is_tcp);
}

TEST(AdbParserTest, WirelessDebuggingServiceNamesDoNotDisplaceReadyUsb) {
    const auto devices = parse_track_devices_payload(
        "adb-ABC-123._adb-tls-connect._tcp\tdevice\n"
        "ABC\tdevice\n"
        "phone._adb._tcp.local.\tdevice\n"
        "[fd00::1]:36121\tdevice\n"
        "adb-usb-serial\tdevice\n");
    ASSERT_EQ(devices.size(), 5U);
    EXPECT_TRUE(devices[0].is_tcp);
    EXPECT_FALSE(devices[1].is_tcp);
    EXPECT_TRUE(devices[2].is_tcp);
    EXPECT_TRUE(devices[3].is_tcp);
    EXPECT_FALSE(devices[4].is_tcp);
    ASSERT_TRUE(select_preferred_device(devices));
    EXPECT_EQ(select_preferred_device(devices)->serial, "ABC");
    ASSERT_TRUE(select_preferred_device(devices, true));
    EXPECT_EQ(select_preferred_device(devices, true)->serial, devices[0].serial);
}

TEST(AdbParserTest, UnavailableRoutesNeverBlockFallback) {
    const auto devices = parse_track_devices_payload(
        "\tdevice\n"
        "USB\tunauthorized\n"
        "192.168.1.44:5555\toffline\n"
        "adb-USB-abc._adb-tls-connect._tcp\tdevice\n");
    const auto selected = select_preferred_device(devices);
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->serial, "adb-USB-abc._adb-tls-connect._tcp");
    EXPECT_TRUE(selected->is_tcp);
    EXPECT_FALSE(select_preferred_device(parse_track_devices_payload(
        "USB\tunauthorized\n192.168.1.44:5555\toffline\n")));
}

TEST(AdbParserTest, ExtractsIpv4FromIpRouteAndAddrShow) {
    const std::string route = "192.168.50.0/24 dev wlan0 proto kernel scope link src 192.168.50.107\n";
    EXPECT_EQ(parse_ipv4_from_ip_output(route), "192.168.50.107");

    const std::string addr = "24: wlan0    inet 10.0.0.42/24 brd 10.0.0.255 scope global wlan0\n";
    EXPECT_EQ(parse_ipv4_from_ip_output(addr), "10.0.0.42");
}

TEST(AdbParserTest, WifiIpParserIgnoresCellularAndSelectsWlanOrHotspot) {
    const std::string cellular_only =
        "1: lo    inet 127.0.0.1/8 scope host lo\n"
        "15: ccmni1    inet 10.70.29.74/8 scope global ccmni1\n"
        "16: rmnet_data0    inet 100.64.1.2/30 scope global rmnet_data0\n";
    EXPECT_EQ(parse_wifi_ipv4_from_ip_output(cellular_only), std::nullopt);

    const std::string cellular_and_wifi =
        "1: lo    inet 127.0.0.1/8 scope host lo\n"
        "15: ccmni1    inet 10.70.29.74/8 scope global ccmni1\n"
        "22: wlan0    inet 10.236.109.42/24 brd 10.236.109.255 scope global wlan0\n";
    EXPECT_EQ(parse_wifi_ipv4_from_ip_output(cellular_and_wifi), "10.236.109.42");

    const std::string hotspot_route =
        "10.0.0.0/8 dev ccmni1 proto kernel scope link src 10.70.29.74\n"
        "192.168.43.0/24 dev ap0 proto kernel scope link src 192.168.43.1\n";
    EXPECT_EQ(parse_wifi_ipv4_from_ip_output(hotspot_route), "192.168.43.1");
}

} // namespace
} // namespace works::dreamteam::xiascreen::adb
