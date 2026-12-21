#pragma once

#include "adb/adb_client.hpp"

#include <algorithm>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace works::dreamteam::xiascreen::adb {

// Tracks phones explicitly disconnected from the Android companion so tracker refreshes and
// USB+Wi-Fi dual-appearance serials do not immediately reconnect the same phone, while keeping
// other authorized phones eligible and clearing suppression on real detach.
class DeviceSuppression {
public:
    using HardwareSerialResolver = std::function<std::optional<std::string>(std::string_view serial)>;

    void record_wifi_handoff(std::string_view usb_serial, std::string_view wifi_serial) {
        if (usb_serial.empty() || wifi_serial.empty()) {
            return;
        }
        const std::string usb(usb_serial);
        const std::string wifi(wifi_serial);
        const auto it = serial_to_hw_.find(usb);
        const std::string hw = (it != serial_to_hw_.end() && !it->second.empty()) ? it->second : usb;
        serial_to_hw_[usb] = hw;
        serial_to_hw_[wifi] = hw;
    }

    [[nodiscard]] std::optional<std::string> known_hardware_serial(std::string_view serial) const {
        if (const auto it = serial_to_hw_.find(std::string(serial));
            it != serial_to_hw_.end() && !it->second.empty()) {
            return it->second;
        }
        return std::nullopt;
    }

    void suppress_phone(
        std::string_view active_serial,
        const std::optional<std::string>& hw_serial,
        const std::vector<AdbDevice>& present_devices,
        const HardwareSerialResolver& resolver = {}) {
        if (active_serial.empty()) {
            return;
        }

        const std::string serial(active_serial);
        std::string resolved_hw;
        if (hw_serial.has_value() && !hw_serial->empty()) {
            resolved_hw = *hw_serial;
            serial_to_hw_[serial] = resolved_hw;
        } else if (const auto it = serial_to_hw_.find(serial);
                   it != serial_to_hw_.end() && !it->second.empty()) {
            resolved_hw = it->second;
        } else if (!is_wireless_serial(serial)) {
            resolved_hw = serial;
            serial_to_hw_[serial] = resolved_hw;
        }

        SuppressedPhone entry;
        entry.serials.insert(serial);
        entry.hardware_serial = resolved_hw;

        if (!entry.hardware_serial.empty()) {
            // Include any known cached sibling serials that share this hardware serial.
            for (const auto& [cached_serial, cached_hw] : serial_to_hw_) {
                if (cached_hw == entry.hardware_serial) {
                    entry.serials.insert(cached_serial);
                }
            }
            for (const auto& d : present_devices) {
                if (d.serial == serial) {
                    continue;
                }
                if (matches_hardware_serial(d, entry.hardware_serial, resolver)) {
                    entry.serials.insert(d.serial);
                }
            }
        }

        for (auto& existing : suppressed_) {
            const bool same_hw =
                !entry.hardware_serial.empty() && existing.hardware_serial == entry.hardware_serial;
            bool overlaps = same_hw;
            if (!overlaps) {
                for (const auto& s : entry.serials) {
                    if (existing.serials.contains(s)) {
                        overlaps = true;
                        break;
                    }
                }
            }
            if (overlaps) {
                existing.serials.insert(entry.serials.begin(), entry.serials.end());
                if (existing.hardware_serial.empty()) {
                    existing.hardware_serial = entry.hardware_serial;
                }
                return;
            }
        }

        suppressed_.push_back(std::move(entry));
    }

    // Reconciles suppression against the latest `adb track-devices` snapshot:
    // - Prunes disappeared serials from suppressed entries and cached maps (so a reused Wi-Fi IP
    //   for another phone can still be selected even while the first phone's USB remains attached).
    // - Expands suppressed phone entries if a dual-appearance sibling serial appears for the same phone.
    // - Clears suppression for any phone once all of its serials have detached from `devices`.
    // Returns true if at least one suppressed phone was cleared due to real detach.
    bool reconcile_devices(
        const std::vector<AdbDevice>& devices,
        const HardwareSerialResolver& resolver = {}) {
        auto is_present = [&](std::string_view serial) {
            return std::any_of(
                devices.begin(),
                devices.end(),
                [&](const AdbDevice& d) { return d.serial == serial; });
        };

        // Prune disappeared serials from cached hardware-serial map first so reused IPs are re-resolved.
        for (auto it = serial_to_hw_.begin(); it != serial_to_hw_.end();) {
            if (!is_present(it->first)) {
                it = serial_to_hw_.erase(it);
            } else {
                ++it;
            }
        }

        // Prune disappeared serials from each suppressed entry, then remove fully-detached entries.
        const std::size_t before = suppressed_.size();
        for (auto& entry : suppressed_) {
            for (auto it = entry.serials.begin(); it != entry.serials.end();) {
                if (!is_present(*it)) {
                    it = entry.serials.erase(it);
                } else {
                    ++it;
                }
            }
        }
        suppressed_.erase(
            std::remove_if(
                suppressed_.begin(),
                suppressed_.end(),
                [](const SuppressedPhone& entry) { return entry.serials.empty(); }),
            suppressed_.end());

        // Expand any remaining suppressed phone with dual-appearance sibling serials in `devices`.
        for (auto& entry : suppressed_) {
            if (entry.hardware_serial.empty()) {
                continue;
            }
            for (const auto& d : devices) {
                if (d.state != "device" || entry.serials.contains(d.serial)) {
                    continue;
                }
                if (matches_hardware_serial(d, entry.hardware_serial, resolver)) {
                    entry.serials.insert(d.serial);
                }
            }
        }

        return suppressed_.size() < before;
    }

    [[nodiscard]] bool is_suppressed(std::string_view serial) const {
        const std::string key(serial);
        for (const auto& entry : suppressed_) {
            if (entry.serials.contains(key)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool has_suppressed_phones() const noexcept {
        return !suppressed_.empty();
    }

    [[nodiscard]] std::optional<AdbDevice> select_eligible_device(
        const std::vector<AdbDevice>& devices,
        bool prefer_tcp,
        std::string_view active_serial = {}) const {
        std::vector<AdbDevice> eligible;
        eligible.reserve(devices.size());
        for (const auto& d : devices) {
            if (!is_suppressed(d.serial)) {
                eligible.push_back(d);
            }
        }
        return select_preferred_device(eligible, prefer_tcp, active_serial);
    }

private:
    struct SuppressedPhone {
        std::set<std::string> serials;
        std::string hardware_serial;
    };

    [[nodiscard]] bool matches_hardware_serial(
        const AdbDevice& device,
        std::string_view expected_hw,
        const HardwareSerialResolver& resolver) {
        if (expected_hw.empty()) {
            return false;
        }
        if (!device.is_tcp && device.serial == expected_hw) {
            serial_to_hw_[device.serial] = std::string(expected_hw);
            return true;
        }
        if (const auto it = serial_to_hw_.find(device.serial); it != serial_to_hw_.end()) {
            return !it->second.empty() && it->second == expected_hw;
        }
        if (device.state == "device" && resolver) {
            const auto hw = resolver(device.serial);
            serial_to_hw_[device.serial] = hw.value_or(std::string{});
            return hw.has_value() && *hw == expected_hw;
        }
        return false;
    }

    std::vector<SuppressedPhone> suppressed_;
    std::unordered_map<std::string, std::string> serial_to_hw_;
};

} // namespace works::dreamteam::xiascreen::adb
