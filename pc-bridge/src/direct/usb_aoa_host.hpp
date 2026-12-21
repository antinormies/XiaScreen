#pragma once

#include "direct/direct_receiver.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace works::dreamteam::xiascreen::direct {

// Android Open Accessory (AOA v1/v2 data channel ONLY — no AOA audio/HID).
inline constexpr std::uint16_t kGoogleUsbVendorId = 0x18D1U;
inline constexpr std::uint16_t kAoaProductIdAccessory = 0x2D00U;
inline constexpr std::uint16_t kAoaProductIdAccessoryAdb = 0x2D01U;

inline constexpr std::uint8_t kAoaRequestGetProtocol = 51U;
inline constexpr std::uint8_t kAoaRequestSendString = 52U;
inline constexpr std::uint8_t kAoaRequestStart = 53U;

struct AoaIdentityStrings {
    std::string manufacturer{"DreamTeam"};
    std::string model{"XiaScreen"};
    std::string description{"XiaScreen Direct USB Receiver"};
    std::string version{"1.0"};
    std::string uri{"https://github.com/antinormies/XiaScreen"};
    std::string serial; // PC short fingerprint / pcId
};

struct AoaTarget {
    std::uint8_t bus = 0;
    std::uint8_t address = 0;
    bool operator==(const AoaTarget&) const = default;
};

struct PhysicalUsbLocation {
    std::uint8_t bus = 0;
    std::vector<std::uint8_t> port_path;
    bool operator==(const PhysicalUsbLocation&) const = default;
};

struct UsbDeviceSummary {
    std::uint8_t bus = 0;
    std::uint8_t address = 0;
    std::uint16_t vendor_id = 0;
    std::uint16_t product_id = 0;
    std::vector<std::uint8_t> port_path;
    std::string manufacturer;
    std::string product;
    bool in_aoa_mode = false;
};

[[nodiscard]] constexpr bool is_aoa_data_device(std::uint16_t vid, std::uint16_t pid) noexcept {
    return vid == kGoogleUsbVendorId &&
           (pid == kAoaProductIdAccessory || pid == kAoaProductIdAccessoryAdb);
}

// Parses strict "<bus>:<address>" target (bus 1..255, address 1..127).
[[nodiscard]] std::optional<AoaTarget> parse_aoa_target(std::string_view text);

// Verifies a re-enumerated AOA device is on the exact same physical USB bus + port topology.
[[nodiscard]] bool matches_reenumerated_location(
    const PhysicalUsbLocation& expected,
    std::uint8_t bus,
    std::span<const std::uint8_t> port_path) noexcept;

[[nodiscard]] std::string format_port_path(std::span<const std::uint8_t> port_path);

// Descriptor-only read-only listing of attached non-hub USB devices (never sends vendor control transfers).
[[nodiscard]] std::vector<UsbDeviceSummary> list_usb_devices_readonly(std::string& error_out);

[[nodiscard]] bool has_libusb_aoa_support() noexcept;

// Targeted USB AOA host backed by libusb-1.0.
// Operates ONLY on the single explicitly selected <bus>:<address> device (and its exact physical
// port topology after AOA re-enumeration). Never probes or switches unrelated USB devices.
class UsbAoaHost {
public:
    UsbAoaHost(
        AoaTarget target,
        AoaIdentityStrings identity,
        std::shared_ptr<DirectReceiver> receiver);
    ~UsbAoaHost();

    UsbAoaHost(const UsbAoaHost&) = delete;
    UsbAoaHost& operator=(const UsbAoaHost&) = delete;

    [[nodiscard]] bool start(std::string& error_out);
    void stop();

private:
    void run_loop(std::stop_token stop_token);

    AoaTarget target_;
    AoaIdentityStrings identity_;
    std::shared_ptr<DirectReceiver> receiver_;
    std::atomic<bool> running_{false};
    std::jthread worker_;
};

} // namespace works::dreamteam::xiascreen::direct
