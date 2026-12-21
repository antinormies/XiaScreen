#include "adb/device_suppression.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::adb {
namespace {

[[nodiscard]] AdbDevice usb_device(std::string serial, std::string state = "device") {
    return AdbDevice{.serial = std::move(serial), .state = std::move(state), .is_tcp = false};
}

[[nodiscard]] AdbDevice wifi_device(std::string serial, std::string state = "device") {
    return AdbDevice{.serial = std::move(serial), .state = std::move(state), .is_tcp = true};
}

TEST(DeviceSuppressionTest, SuppressesDisconnectedUsbPhoneAcrossRefreshesUntilRealDetach) {
    DeviceSuppression suppression;
    const std::vector<AdbDevice> attached = {usb_device("PHONE_A")};

    suppression.suppress_phone("PHONE_A", std::nullopt, attached);
    EXPECT_TRUE(suppression.is_suppressed("PHONE_A"));

    // Tracker refresh with the same phone still attached must not reconnect it.
    EXPECT_FALSE(suppression.reconcile_devices(attached));
    EXPECT_FALSE(suppression.select_eligible_device(attached, false).has_value());

    // Real detach clears suppression.
    const std::vector<AdbDevice> empty;
    EXPECT_TRUE(suppression.reconcile_devices(empty));
    EXPECT_FALSE(suppression.has_suppressed_phones());
    EXPECT_FALSE(suppression.is_suppressed("PHONE_A"));

    // New attachment is eligible again.
    const auto selected = suppression.select_eligible_device(attached, false);
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->serial, "PHONE_A");
}

TEST(DeviceSuppressionTest, ReorderedDevicesKeepCurrentRouteUntilPreferredTransportIsReady) {
    DeviceSuppression suppression;
    const auto wifi = wifi_device("adb-ABC-123._adb-tls-connect._tcp");
    const auto other = wifi_device("192.168.1.88:5555");
    const auto usb = usb_device("ABC");
    const auto reordered = suppression.select_eligible_device(
        {usb_device("ABC", "offline"), other, wifi}, false, wifi.serial);
    ASSERT_TRUE(reordered);
    EXPECT_EQ(reordered->serial, wifi.serial);

    const auto both = suppression.select_eligible_device({other, wifi, usb}, false, wifi.serial);
    ASSERT_TRUE(both);
    EXPECT_EQ(both->serial, usb.serial);
    const auto unplugged = suppression.select_eligible_device({wifi}, false, usb.serial);
    ASSERT_TRUE(unplugged);
    EXPECT_EQ(unplugged->serial, wifi.serial);
    const auto wireless_preferred = suppression.select_eligible_device({usb, wifi}, true, usb.serial);
    ASSERT_TRUE(wireless_preferred);
    EXPECT_EQ(wireless_preferred->serial, wifi.serial);
    const auto wifi_lost = suppression.select_eligible_device({usb}, true, wifi.serial);
    ASSERT_TRUE(wifi_lost);
    EXPECT_EQ(wifi_lost->serial, usb.serial);
}

TEST(DeviceSuppressionTest, WirelessServiceNameIsNeverCachedAsHardwareIdentity) {
    DeviceSuppression suppression;
    const auto wifi = wifi_device("adb-ABC-123._adb-tls-connect._tcp");
    const std::vector<AdbDevice> dual{wifi, usb_device("ABC")};
    suppression.suppress_phone(wifi.serial, std::nullopt, dual);
    EXPECT_FALSE(suppression.known_hardware_serial(wifi.serial));
    suppression.suppress_phone(wifi.serial, std::string("ABC"), dual);
    EXPECT_FALSE(suppression.select_eligible_device(dual, false, wifi.serial));
    EXPECT_FALSE(suppression.select_eligible_device(dual, true, wifi.serial));
}

TEST(DeviceSuppressionTest, SuppressesBothUsbAndWifiSerialsOnDualAppearanceViaHandoffAndHardwareSerial) {
    // Case 1: Wi-Fi handoff alias recorded when switching USB -> Wi-Fi.
    {
        DeviceSuppression suppression;
        suppression.record_wifi_handoff("PHONE_A", "192.168.1.42:5555");
        const std::vector<AdbDevice> dual = {
            usb_device("PHONE_A"),
            wifi_device("192.168.1.42:5555"),
        };

        suppression.suppress_phone("192.168.1.42:5555", std::nullopt, dual);
        EXPECT_TRUE(suppression.is_suppressed("192.168.1.42:5555"));
        EXPECT_TRUE(suppression.is_suppressed("PHONE_A"));
        EXPECT_FALSE(suppression.select_eligible_device(dual, true).has_value());
        EXPECT_FALSE(suppression.select_eligible_device(dual, false).has_value());

        // Unplugging USB while Wi-Fi is still attached must NOT clear suppression or reconnect Wi-Fi.
        const std::vector<AdbDevice> wifi_only = {wifi_device("192.168.1.42:5555")};
        EXPECT_FALSE(suppression.reconcile_devices(wifi_only));
        EXPECT_FALSE(suppression.select_eligible_device(wifi_only, true).has_value());

        // Detaching Wi-Fi as well clears suppression.
        EXPECT_TRUE(suppression.reconcile_devices({}));
        EXPECT_FALSE(suppression.has_suppressed_phones());
    }

    // Case 2: Manual `adb connect` (no handoff recorded), matched by hardware serial (`ro.serialno`).
    {
        DeviceSuppression suppression;
        const std::vector<AdbDevice> dual = {
            usb_device("PHONE_A"),
            wifi_device("192.168.1.42:5555"),
        };
        auto resolver = [](std::string_view serial) -> std::optional<std::string> {
            if (serial == "192.168.1.42:5555" || serial == "PHONE_A") {
                return std::string("PHONE_A");
            }
            return std::nullopt;
        };

        // Disconnect while streaming over USB -> suppresses Wi-Fi sibling too.
        suppression.suppress_phone("PHONE_A", std::string("PHONE_A"), dual, resolver);
        EXPECT_TRUE(suppression.is_suppressed("PHONE_A"));
        EXPECT_TRUE(suppression.is_suppressed("192.168.1.42:5555"));
        EXPECT_FALSE(suppression.select_eligible_device(dual, false).has_value());
        EXPECT_FALSE(suppression.select_eligible_device(dual, true).has_value());
    }
}

TEST(DeviceSuppressionTest, KeepsAnotherAuthorizedPhoneEligibleToConnect) {
    DeviceSuppression suppression;
    suppression.record_wifi_handoff("PHONE_A", "192.168.1.42:5555");

    const std::vector<AdbDevice> both_phones = {
        usb_device("PHONE_A"),
        wifi_device("192.168.1.42:5555"),
        usb_device("PHONE_B"),
    };
    auto resolver = [](std::string_view serial) -> std::optional<std::string> {
        if (serial == "192.168.1.42:5555") return std::string("PHONE_A");
        if (serial == "192.168.1.99:5555") return std::string("PHONE_B");
        return std::nullopt;
    };

    suppression.suppress_phone("192.168.1.42:5555", std::string("PHONE_A"), both_phones, resolver);
    EXPECT_FALSE(suppression.reconcile_devices(both_phones, resolver));

    // Phone A is suppressed on both transports, while Phone B is immediately eligible.
    const auto selected = suppression.select_eligible_device(both_phones, true);
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->serial, "PHONE_B");

    // Another Wi-Fi phone (Phone B over Wi-Fi) is also eligible and not confused with Phone A.
    const std::vector<AdbDevice> wifi_b = {
        wifi_device("192.168.1.42:5555"),
        wifi_device("192.168.1.99:5555"),
    };
    EXPECT_FALSE(suppression.reconcile_devices(wifi_b, resolver));
    const auto selected_wifi = suppression.select_eligible_device(wifi_b, true);
    ASSERT_TRUE(selected_wifi.has_value());
    EXPECT_EQ(selected_wifi->serial, "192.168.1.99:5555");
}

TEST(DeviceSuppressionTest, PrunesDetachedWifiAliasSoReusedIpBelongsToNewPhone) {
    DeviceSuppression suppression;
    suppression.record_wifi_handoff("PHONE_A", "192.168.1.42:5555");

    // Phone A detaches completely without ever being suppressed -> cached IP alias must be pruned.
    EXPECT_FALSE(suppression.reconcile_devices({}));
    EXPECT_FALSE(suppression.known_hardware_serial("192.168.1.42:5555").has_value());

    // Later, Phone B gets the same LAN IP (192.168.1.42:5555) while Phone A is on USB and disconnects.
    const std::vector<AdbDevice> attached = {
        usb_device("PHONE_A"),
        wifi_device("192.168.1.42:5555"),
    };
    auto resolver = [](std::string_view serial) -> std::optional<std::string> {
        if (serial == "192.168.1.42:5555") return std::string("PHONE_B");
        return std::nullopt;
    };

    suppression.suppress_phone("PHONE_A", std::string("PHONE_A"), attached, resolver);
    EXPECT_TRUE(suppression.is_suppressed("PHONE_A"));
    EXPECT_FALSE(suppression.is_suppressed("192.168.1.42:5555"));
    const auto selected = suppression.select_eligible_device(attached, true);
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->serial, "192.168.1.42:5555");
}

TEST(DeviceSuppressionTest, PrunesDisappearedWifiSerialWhileUsbRemainsSoWifiPhoneBAtSameIpIsEligible) {
    DeviceSuppression suppression;
    suppression.record_wifi_handoff("PHONE_A", "192.168.1.42:5555");
    const std::vector<AdbDevice> dual = {
        usb_device("PHONE_A"),
        wifi_device("192.168.1.42:5555"),
    };

    suppression.suppress_phone("192.168.1.42:5555", std::nullopt, dual);
    EXPECT_TRUE(suppression.is_suppressed("PHONE_A"));
    EXPECT_TRUE(suppression.is_suppressed("192.168.1.42:5555"));

    // Wi-Fi A disconnects while USB A stays plugged in -> prune 192.168.1.42:5555 from suppressed set.
    const std::vector<AdbDevice> usb_only = {usb_device("PHONE_A")};
    EXPECT_FALSE(suppression.reconcile_devices(usb_only));
    EXPECT_TRUE(suppression.is_suppressed("PHONE_A"));
    EXPECT_FALSE(suppression.is_suppressed("192.168.1.42:5555"));

    // Now Phone B connects over Wi-Fi using the reused IP 192.168.1.42:5555 while USB A is still attached.
    const std::vector<AdbDevice> usb_a_wifi_b = {
        usb_device("PHONE_A"),
        wifi_device("192.168.1.42:5555"),
    };
    auto resolver = [](std::string_view serial) -> std::optional<std::string> {
        if (serial == "192.168.1.42:5555") return std::string("PHONE_B");
        return std::nullopt;
    };
    EXPECT_FALSE(suppression.reconcile_devices(usb_a_wifi_b, resolver));
    EXPECT_TRUE(suppression.is_suppressed("PHONE_A"));
    EXPECT_FALSE(suppression.is_suppressed("192.168.1.42:5555"));

    const auto selected = suppression.select_eligible_device(usb_a_wifi_b, true);
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ(selected->serial, "192.168.1.42:5555");
}

} // namespace
} // namespace works::dreamteam::xiascreen::adb
