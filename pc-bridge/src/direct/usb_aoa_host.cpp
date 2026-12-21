#include "direct/usb_aoa_host.hpp"

#ifdef XIASCREEN_HAS_LIBUSB
#include <libusb.h>
#endif

#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

namespace works::dreamteam::xiascreen::direct {

std::optional<AoaTarget> parse_aoa_target(std::string_view text) {
    const std::size_t colon = text.find(':');
    if (colon == std::string_view::npos || colon == 0U || colon + 1U >= text.size()) {
        return std::nullopt;
    }
    const std::string_view bus_sv = text.substr(0, colon);
    const std::string_view addr_sv = text.substr(colon + 1U);
    if (addr_sv.find(':') != std::string_view::npos) {
        return std::nullopt;
    }
    unsigned int bus = 0;
    unsigned int addr = 0;
    const auto [b_end, b_ec] = std::from_chars(bus_sv.data(), bus_sv.data() + bus_sv.size(), bus);
    const auto [a_end, a_ec] = std::from_chars(addr_sv.data(), addr_sv.data() + addr_sv.size(), addr);
    if (b_ec != std::errc{} || b_end != bus_sv.data() + bus_sv.size() ||
        a_ec != std::errc{} || a_end != addr_sv.data() + addr_sv.size()) {
        return std::nullopt;
    }
    if (bus < 1U || bus > 255U || addr < 1U || addr > 127U) {
        return std::nullopt;
    }
    return AoaTarget{static_cast<std::uint8_t>(bus), static_cast<std::uint8_t>(addr)};
}

bool matches_reenumerated_location(
    const PhysicalUsbLocation& expected,
    std::uint8_t bus,
    std::span<const std::uint8_t> port_path) noexcept {
    if (expected.bus == 0U || expected.port_path.empty() || port_path.empty()) {
        return false;
    }
    if (expected.bus != bus || expected.port_path.size() != port_path.size()) {
        return false;
    }
    for (std::size_t i = 0; i < port_path.size(); ++i) {
        if (expected.port_path[i] != port_path[i]) {
            return false;
        }
    }
    return true;
}

std::string format_port_path(std::span<const std::uint8_t> port_path) {
    if (port_path.empty()) {
        return "-";
    }
    std::ostringstream oss;
    for (std::size_t i = 0; i < port_path.size(); ++i) {
        if (i > 0U) oss << '.';
        oss << static_cast<unsigned int>(port_path[i]);
    }
    return oss.str();
}

bool has_libusb_aoa_support() noexcept {
#ifdef XIASCREEN_HAS_LIBUSB
    return true;
#else
    return false;
#endif
}

#ifdef XIASCREEN_HAS_LIBUSB
namespace {

constexpr std::uint8_t kAoaReqTypeOut =
    static_cast<std::uint8_t>(LIBUSB_ENDPOINT_OUT) |
    static_cast<std::uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
    static_cast<std::uint8_t>(LIBUSB_RECIPIENT_DEVICE);
constexpr std::uint8_t kAoaReqTypeIn =
    static_cast<std::uint8_t>(LIBUSB_ENDPOINT_IN) |
    static_cast<std::uint8_t>(LIBUSB_REQUEST_TYPE_VENDOR) |
    static_cast<std::uint8_t>(LIBUSB_RECIPIENT_DEVICE);

[[nodiscard]] std::vector<std::uint8_t> query_port_path(libusb_device* dev) {
    std::array<std::uint8_t, 8> ports{};
    const int n = libusb_get_port_numbers(dev, ports.data(), static_cast<int>(ports.size()));
    if (n <= 0) {
        return {};
    }
    return std::vector<std::uint8_t>(ports.begin(), ports.begin() + n);
}

[[nodiscard]] std::string read_string_descriptor_safe(libusb_device_handle* h, std::uint8_t idx) {
    if (!h || idx == 0U) return {};
    std::array<unsigned char, 128> buf{};
    const int rc = libusb_get_string_descriptor_ascii(h, idx, buf.data(), static_cast<int>(buf.size() - 1U));
    if (rc <= 0) return {};
    return std::string(reinterpret_cast<const char*>(buf.data()), static_cast<std::size_t>(rc));
}

class LibusbBulkLink final : public DirectByteLink {
public:
    LibusbBulkLink(libusb_device_handle* handle, unsigned char ep_out)
        : handle_(handle), ep_out_(ep_out) {}

    bool write_bytes(std::span<const std::byte> data) override {
        std::lock_guard<std::mutex> lock(write_mutex_);
        if (closed_ || !handle_) {
            return false;
        }
        std::size_t offset = 0;
        while (offset < data.size()) {
            const int chunk = static_cast<int>(std::min<std::size_t>(data.size() - offset, 16384U));
            int transferred = 0;
            const int rc = libusb_bulk_transfer(
                handle_,
                ep_out_,
                reinterpret_cast<unsigned char*>(const_cast<std::byte*>(data.data() + offset)),
                chunk,
                &transferred,
                1500);
            if (rc != 0 || transferred <= 0) {
                return false;
            }
            offset += static_cast<std::size_t>(transferred);
        }
        return true;
    }

    void close() override {
        std::lock_guard<std::mutex> lock(write_mutex_);
        closed_ = true;
    }

    [[nodiscard]] bool is_closed() const {
        std::lock_guard<std::mutex> lock(write_mutex_);
        return closed_;
    }

private:
    mutable std::mutex write_mutex_;
    libusb_device_handle* handle_;
    unsigned char ep_out_;
    bool closed_ = false;
};

[[nodiscard]] bool send_aoa_string(libusb_device_handle* handle, std::uint16_t index, const std::string& val) {
    std::vector<unsigned char> buf(val.begin(), val.end());
    buf.push_back(0);
    const int rc = libusb_control_transfer(
        handle,
        kAoaReqTypeOut,
        kAoaRequestSendString,
        0,
        index,
        buf.data(),
        static_cast<std::uint16_t>(buf.size()),
        1000);
    return rc >= 0;
}

[[nodiscard]] bool try_switch_targeted_device_to_aoa(libusb_device_handle* handle, const AoaIdentityStrings& id) {
    std::array<unsigned char, 2> proto{};
    const int rc = libusb_control_transfer(
        handle,
        kAoaReqTypeIn,
        kAoaRequestGetProtocol,
        0,
        0,
        proto.data(),
        static_cast<std::uint16_t>(proto.size()),
        500);
    if (rc < 2) {
        return false;
    }
    const std::uint16_t aoa_version = static_cast<std::uint16_t>(proto[0]) |
                                      (static_cast<std::uint16_t>(proto[1]) << 8U);
    if (aoa_version < 1U) {
        return false;
    }
    if (!send_aoa_string(handle, 0, id.manufacturer) ||
        !send_aoa_string(handle, 1, id.model) ||
        !send_aoa_string(handle, 2, id.description) ||
        !send_aoa_string(handle, 3, id.version) ||
        !send_aoa_string(handle, 4, id.uri) ||
        !send_aoa_string(handle, 5, id.serial)) {
        return false;
    }
    // Start AOA data mode ONLY (request 53; never enable AOA audio or HID).
    const int start_rc = libusb_control_transfer(
        handle,
        kAoaReqTypeOut,
        kAoaRequestStart,
        0,
        0,
        nullptr,
        0,
        1000);
    return start_rc >= 0;
}

[[nodiscard]] bool find_bulk_endpoints(
    libusb_device* dev,
    int& iface_out,
    unsigned char& ep_in_out,
    unsigned char& ep_out_out) {
    libusb_config_descriptor* cfg = nullptr;
    if (libusb_get_active_config_descriptor(dev, &cfg) != 0 || !cfg) {
        return false;
    }
    bool found = false;
    for (int i = 0; i < cfg->bNumInterfaces && !found; ++i) {
        const libusb_interface& iface = cfg->interface[i];
        for (int a = 0; a < iface.num_altsetting && !found; ++a) {
            const libusb_interface_descriptor& alt = iface.altsetting[a];
            unsigned char ep_in = 0;
            unsigned char ep_out = 0;
            for (int e = 0; e < alt.bNumEndpoints; ++e) {
                const libusb_endpoint_descriptor& ep = alt.endpoint[e];
                if ((ep.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) != LIBUSB_TRANSFER_TYPE_BULK) {
                    continue;
                }
                if ((ep.bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK) == LIBUSB_ENDPOINT_IN) {
                    ep_in = ep.bEndpointAddress;
                } else {
                    ep_out = ep.bEndpointAddress;
                }
            }
            if (ep_in != 0 && ep_out != 0) {
                iface_out = alt.bInterfaceNumber;
                ep_in_out = ep_in;
                ep_out_out = ep_out;
                found = true;
            }
        }
    }
    libusb_free_config_descriptor(cfg);
    return found;
}

} // namespace

std::vector<UsbDeviceSummary> list_usb_devices_readonly(std::string& error_out) {
    std::vector<UsbDeviceSummary> out;
    libusb_context* ctx = nullptr;
    if (libusb_init(&ctx) != 0 || !ctx) {
        error_out = "libusb_init failed";
        return out;
    }
    libusb_device** list = nullptr;
    const ssize_t count = libusb_get_device_list(ctx, &list);
    if (count < 0) {
        error_out = "libusb_get_device_list failed";
        libusb_exit(ctx);
        return out;
    }
    for (ssize_t i = 0; i < count; ++i) {
        libusb_device* dev = list[i];
        libusb_device_descriptor desc{};
        if (libusb_get_device_descriptor(dev, &desc) != 0) continue;
        if (desc.bDeviceClass == LIBUSB_CLASS_HUB) continue;

        UsbDeviceSummary info;
        info.bus = libusb_get_bus_number(dev);
        info.address = libusb_get_device_address(dev);
        info.vendor_id = desc.idVendor;
        info.product_id = desc.idProduct;
        info.port_path = query_port_path(dev);
        info.in_aoa_mode = is_aoa_data_device(desc.idVendor, desc.idProduct);

        // Read standard descriptor strings only if accessible; never send vendor control transfers.
        libusb_device_handle* h = nullptr;
        if (libusb_open(dev, &h) == 0 && h) {
            info.manufacturer = read_string_descriptor_safe(h, desc.iManufacturer);
            info.product = read_string_descriptor_safe(h, desc.iProduct);
            libusb_close(h);
        }
        out.push_back(std::move(info));
    }
    libusb_free_device_list(list, 1);
    libusb_exit(ctx);
    return out;
}
#else
std::vector<UsbDeviceSummary> list_usb_devices_readonly(std::string& error_out) {
    error_out = "libusb-1.0 not compiled in";
    return {};
}
#endif

UsbAoaHost::UsbAoaHost(
    AoaTarget target,
    AoaIdentityStrings identity,
    std::shared_ptr<DirectReceiver> receiver)
    : target_(target), identity_(std::move(identity)), receiver_(std::move(receiver)) {}

UsbAoaHost::~UsbAoaHost() {
    stop();
}

bool UsbAoaHost::start(std::string& error_out) {
#ifndef XIASCREEN_HAS_LIBUSB
    error_out = "USB AOA host not compiled in (libusb-1.0 not found)";
    return false;
#else
    if (target_.bus == 0U || target_.address == 0U) {
        error_out = "Explicit --aoa <bus>:<address> target is required";
        return false;
    }
    if (running_.exchange(true)) {
        return true;
    }
    error_out.clear();
    worker_ = std::jthread([this](std::stop_token st) { run_loop(st); });
    return true;
#endif
}

void UsbAoaHost::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
}

#ifdef XIASCREEN_HAS_LIBUSB
void UsbAoaHost::run_loop(std::stop_token stop_token) {
    libusb_context* ctx = nullptr;
    if (libusb_init(&ctx) != 0 || !ctx) {
        return;
    }

    struct LibusbCtxGuard {
        libusb_context* c;
        ~LibusbCtxGuard() { libusb_exit(c); }
    } ctx_guard{ctx};

    std::optional<PhysicalUsbLocation> pinned_location;
    bool switch_attempted = false;

    while (!stop_token.stop_requested() && running_.load()) {
        libusb_device** list = nullptr;
        const ssize_t count = libusb_get_device_list(ctx, &list);
        if (count > 0 && list) {
            libusb_device* aoa_dev = nullptr;
            libusb_device* switch_candidate = nullptr;

            for (ssize_t i = 0; i < count; ++i) {
                libusb_device* dev = list[i];
                libusb_device_descriptor desc{};
                if (libusb_get_device_descriptor(dev, &desc) != 0) continue;
                if (desc.bDeviceClass == LIBUSB_CLASS_HUB) continue;

                const std::uint8_t bus = libusb_get_bus_number(dev);
                const std::uint8_t addr = libusb_get_device_address(dev);
                const auto path = query_port_path(dev);

                if (pinned_location.has_value()) {
                    // After switching, ONLY match an AOA device at the exact same physical port topology!
                    if (is_aoa_data_device(desc.idVendor, desc.idProduct) &&
                        matches_reenumerated_location(*pinned_location, bus, path)) {
                        aoa_dev = dev;
                        libusb_ref_device(aoa_dev);
                        break;
                    }
                } else if (bus == target_.bus && addr == target_.address) {
                    if (path.empty()) {
                        std::cerr << "[xiascreen-usb] Target " << static_cast<int>(bus) << ":"
                                  << static_cast<int>(addr)
                                  << " has no USB port topology; refusing unsafe AOA switch.\n";
                        break;
                    }
                    pinned_location = PhysicalUsbLocation{bus, path};
                    if (is_aoa_data_device(desc.idVendor, desc.idProduct)) {
                        aoa_dev = dev;
                        libusb_ref_device(aoa_dev);
                    } else if (!switch_attempted) {
                        switch_candidate = dev;
                        libusb_ref_device(switch_candidate);
                    }
                    break;
                }
            }

            libusb_free_device_list(list, 1);

            if (switch_candidate) {
                switch_attempted = true;
                libusb_device_handle* h = nullptr;
                if (libusb_open(switch_candidate, &h) == 0 && h) {
                    const bool switched = try_switch_targeted_device_to_aoa(h, identity_);
                    libusb_close(h);
                    if (switched) {
                        std::cout << "[xiascreen-usb] Switched targeted device "
                                  << static_cast<int>(target_.bus) << ":" << static_cast<int>(target_.address)
                                  << " (port " << format_port_path(pinned_location->port_path)
                                  << ") into AOA data mode; waiting for re-enumeration...\n";
                    } else {
                        std::cerr << "[xiascreen-usb] Targeted device "
                                  << static_cast<int>(target_.bus) << ":" << static_cast<int>(target_.address)
                                  << " did not accept AOA mode.\n";
                    }
                } else {
                    std::cerr << "[xiascreen-usb] Could not open targeted USB device "
                              << static_cast<int>(target_.bus) << ":" << static_cast<int>(target_.address)
                              << " (check USB permissions / udev rules).\n";
                }
                libusb_unref_device(switch_candidate);
            }

            if (aoa_dev) {
                int iface = 0;
                unsigned char ep_in = 0;
                unsigned char ep_out = 0;
                libusb_device_handle* handle = nullptr;
                if (find_bulk_endpoints(aoa_dev, iface, ep_in, ep_out) &&
                    libusb_open(aoa_dev, &handle) == 0 && handle) {
                    if (libusb_claim_interface(handle, iface) == 0) {
                        auto link = std::make_shared<LibusbBulkLink>(handle, ep_out);
                        std::string err;
                        auto peer = receiver_->attach_byte_link(ChannelKind::UsbAoa, link, err);
                        if (peer) {
                            std::cout << "[xiascreen-usb] Targeted USB AOA bulk channel opened (TLS 1.3 ready).\n";
                            std::array<unsigned char, 32768> rx_buf{};
                            while (!stop_token.stop_requested() && running_.load() && !link->is_closed()) {
                                int transferred = 0;
                                const int rc = libusb_bulk_transfer(
                                    handle, ep_in, rx_buf.data(), static_cast<int>(rx_buf.size()), &transferred, 250);
                                if (rc == 0 && transferred > 0) {
                                    peer->feed_encrypted_bytes(std::span<const std::byte>{
                                        reinterpret_cast<const std::byte*>(rx_buf.data()),
                                        static_cast<std::size_t>(transferred),
                                    });
                                } else if (rc == LIBUSB_ERROR_TIMEOUT) {
                                    continue;
                                } else {
                                    break;
                                }
                            }
                            peer->close();
                        }
                        libusb_release_interface(handle, iface);
                    }
                    libusb_close(handle);
                }
                libusb_unref_device(aoa_dev);
            }
        }

        for (int i = 0; i < 10 && !stop_token.stop_requested() && running_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds{100});
        }
    }
}
#else
void UsbAoaHost::run_loop(std::stop_token) {}
#endif

} // namespace works::dreamteam::xiascreen::direct
