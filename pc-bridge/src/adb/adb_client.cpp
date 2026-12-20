#include "adb/adb_client.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>

namespace works::dreamteam::xiascreen::adb {

namespace {

constexpr std::uint16_t kAdbServerPort = 5037;

[[nodiscard]] bool looks_like_tcp_serial(std::string_view serial) noexcept {
    return serial.find(':') != std::string_view::npos;
}

[[nodiscard]] std::optional<std::size_t> parse_hex4(std::string_view hex) noexcept {
    if (hex.size() != 4U) {
        return std::nullopt;
    }
    std::size_t value = 0;
    const auto [ptr, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), value, 16);
    if (ec != std::errc{} || ptr != hex.data() + hex.size()) {
        return std::nullopt;
    }
    return value;
}

} // namespace

std::vector<AdbDevice> parse_track_devices_payload(std::string_view payload) {
    std::vector<AdbDevice> devices;
    std::size_t pos = 0;
    while (pos < payload.size()) {
        std::size_t eol = payload.find('\n', pos);
        if (eol == std::string_view::npos) {
            eol = payload.size();
        }
        std::string_view line = payload.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1U);
        }
        pos = (eol < payload.size()) ? (eol + 1U) : payload.size();

        if (line.empty()) {
            continue;
        }
        const std::size_t sep = line.find_first_of("\t ");
        if (sep == std::string_view::npos) {
            continue;
        }
        const std::string_view serial = line.substr(0, sep);
        std::size_t state_start = line.find_first_not_of("\t ", sep);
        if (state_start == std::string_view::npos) {
            continue;
        }
        const std::size_t state_end = line.find_first_of("\t ", state_start);
        const std::string_view state = (state_end == std::string_view::npos)
                                           ? line.substr(state_start)
                                           : line.substr(state_start, state_end - state_start);
        devices.push_back(AdbDevice{
            .serial = std::string(serial),
            .state = std::string(state),
            .is_tcp = looks_like_tcp_serial(serial),
        });
    }
    return devices;
}

std::optional<AdbDevice> select_preferred_device(const std::vector<AdbDevice>& devices) {
    // Prefer ready USB device over Wi-Fi TCP device for lowest latency & highest stability.
    for (const auto& d : devices) {
        if (d.state == "device" && !d.is_tcp) {
            return d;
        }
    }
    for (const auto& d : devices) {
        if (d.state == "device") {
            return d;
        }
    }
    return std::nullopt;
}

std::optional<std::string> parse_ipv4_from_ip_output(std::string_view output) {
    // Matches `inet 192.168.1.42/24` or `src 192.168.1.42`
    const std::size_t inet_pos = output.find("inet ");
    if (inet_pos != std::string_view::npos) {
        const std::size_t start = inet_pos + 5U;
        const std::size_t end = output.find_first_of("/ \r\n\t", start);
        const std::string_view ip =
            (end == std::string_view::npos) ? output.substr(start) : output.substr(start, end - start);
        if (!ip.empty() && ip != "127.0.0.1") {
            return std::string(ip);
        }
    }
    const std::size_t src_pos = output.find("src ");
    if (src_pos != std::string_view::npos) {
        const std::size_t start = src_pos + 4U;
        const std::size_t end = output.find_first_of(" \r\n\t", start);
        const std::string_view ip =
            (end == std::string_view::npos) ? output.substr(start) : output.substr(start, end - start);
        if (!ip.empty() && ip != "127.0.0.1") {
            return std::string(ip);
        }
    }
    return std::nullopt;
}

AdbDeviceTracker::AdbDeviceTracker(
    asio::io_context& io,
    std::filesystem::path adb_executable,
    DevicesCallback on_devices)
    : io_(io),
      adb_exe_(std::move(adb_executable)),
      on_devices_(std::move(on_devices)),
      socket_(io),
      retry_timer_(io) {}

void AdbDeviceTracker::start() {
    stopped_ = false;
    connect_and_track();
}

void AdbDeviceTracker::stop() {
    stopped_ = true;
    std::error_code ec;
    retry_timer_.cancel();
    socket_.close(ec);
}

void AdbDeviceTracker::connect_and_track() {
    if (stopped_) {
        return;
    }

    std::error_code ec;
    socket_.close(ec);
    socket_ = asio::ip::tcp::socket(io_);

    const asio::ip::tcp::endpoint ep(asio::ip::make_address("127.0.0.1"), kAdbServerPort);
    auto self = shared_from_this();
    socket_.async_connect(ep, [this, self](std::error_code connect_ec) {
        if (stopped_) {
            return;
        }
        if (connect_ec) {
            if (!tried_start_server_ && !adb_exe_.empty()) {
                tried_start_server_ = true;
                (void)AdbCommands(adb_exe_).ensure_server_started();
            }
            schedule_retry();
            return;
        }

        tried_start_server_ = false;
        static constexpr std::string_view kTrackReq = "0012host:track-devices";
        asio::async_write(
            socket_,
            asio::buffer(kTrackReq.data(), kTrackReq.size()),
            [this, self](std::error_code write_ec, std::size_t) {
                if (stopped_ || write_ec) {
                    schedule_retry();
                    return;
                }
                asio::async_read(
                    socket_,
                    asio::buffer(len_buf_.data(), len_buf_.size()),
                    [this, self](std::error_code status_ec, std::size_t) {
                        if (stopped_ || status_ec) {
                            schedule_retry();
                            return;
                        }
                        if (std::string_view(len_buf_.data(), 4U) != "OKAY") {
                            schedule_retry();
                            return;
                        }
                        read_next_length();
                    });
            });
    });
}

void AdbDeviceTracker::read_next_length() {
    if (stopped_) {
        return;
    }
    auto self = shared_from_this();
    asio::async_read(
        socket_,
        asio::buffer(len_buf_.data(), len_buf_.size()),
        [this, self](std::error_code ec, std::size_t) {
            if (stopped_ || ec) {
                if (!stopped_ && on_devices_) {
                    on_devices_({});
                }
                schedule_retry();
                return;
            }
            const auto length = parse_hex4(std::string_view(len_buf_.data(), 4U));
            if (!length.has_value()) {
                schedule_retry();
                return;
            }
            if (*length == 0U) {
                if (on_devices_) {
                    on_devices_({});
                }
                read_next_length();
                return;
            }
            read_payload(*length);
        });
}

void AdbDeviceTracker::read_payload(std::size_t length) {
    payload_buf_.assign(length, '\0');
    auto self = shared_from_this();
    asio::async_read(
        socket_,
        asio::buffer(payload_buf_.data(), payload_buf_.size()),
        [this, self](std::error_code ec, std::size_t) {
            if (stopped_ || ec) {
                schedule_retry();
                return;
            }
            if (on_devices_) {
                on_devices_(parse_track_devices_payload(payload_buf_));
            }
            read_next_length();
        });
}

void AdbDeviceTracker::schedule_retry() {
    if (stopped_) {
        return;
    }
    retry_timer_.expires_after(std::chrono::milliseconds{500});
    auto self = shared_from_this();
    retry_timer_.async_wait([this, self](std::error_code ec) {
        if (!ec && !stopped_) {
            connect_and_track();
        }
    });
}

AdbCommands::AdbCommands(std::filesystem::path adb_executable) : adb_exe_(std::move(adb_executable)) {}

bool AdbCommands::ensure_server_started() const {
    const auto res = platform::run_command_capture(
        {adb_exe_.string(), "start-server"},
        std::chrono::milliseconds{8000});
    return res.exit_code == 0;
}

bool AdbCommands::push_file(
    std::string_view serial,
    const std::filesystem::path& local_path,
    std::string_view remote_path,
    std::string& error_out) const {
    const auto res = platform::run_command_capture(
        {adb_exe_.string(), "-s", std::string(serial), "push", local_path.string(), std::string(remote_path)},
        std::chrono::milliseconds{10000});
    if (res.exit_code != 0) {
        error_out = res.output;
        return false;
    }
    return true;
}

bool AdbCommands::setup_reverse(
    std::string_view serial,
    std::string_view abstract_socket_name,
    std::uint16_t local_port,
    std::string& error_out) const {
    const auto res = platform::run_command_capture(
        {
            adb_exe_.string(),
            "-s",
            std::string(serial),
            "reverse",
            "localabstract:" + std::string(abstract_socket_name),
            "tcp:" + std::to_string(local_port),
        },
        std::chrono::milliseconds{5000});
    if (res.exit_code != 0) {
        error_out = res.output;
        return false;
    }
    return true;
}

void AdbCommands::remove_reverse(std::string_view serial, std::string_view abstract_socket_name) const {
    (void)platform::run_command_capture(
        {
            adb_exe_.string(),
            "-s",
            std::string(serial),
            "reverse",
            "--remove",
            "localabstract:" + std::string(abstract_socket_name),
        },
        std::chrono::milliseconds{3000});
}

std::optional<std::string> AdbCommands::query_device_wifi_ip(std::string_view serial) const {
    const auto route_res = platform::run_command_capture(
        {adb_exe_.string(), "-s", std::string(serial), "shell", "ip", "route"},
        std::chrono::milliseconds{4000});
    if (route_res.exit_code == 0) {
        if (const auto ip = parse_ipv4_from_ip_output(route_res.output); ip.has_value()) {
            return ip;
        }
    }
    const auto wlan_res = platform::run_command_capture(
        {adb_exe_.string(), "-s", std::string(serial), "shell", "ip", "-o", "-4", "addr", "show", "wlan0"},
        std::chrono::milliseconds{4000});
    if (wlan_res.exit_code == 0) {
        return parse_ipv4_from_ip_output(wlan_res.output);
    }
    return std::nullopt;
}

std::optional<std::string> AdbCommands::switch_device_to_wifi(
    std::string_view serial,
    std::uint16_t tcp_port,
    std::string& error_out) const {
    const auto ip = query_device_wifi_ip(serial);
    if (!ip.has_value()) {
        error_out = "Could not detect phone Wi-Fi IPv4 address (ensure phone is connected to 5 GHz Wi-Fi).";
        return std::nullopt;
    }

    const auto tcpip_res = platform::run_command_capture(
        {adb_exe_.string(), "-s", std::string(serial), "tcpip", std::to_string(tcp_port)},
        std::chrono::milliseconds{5000});
    if (tcpip_res.exit_code != 0) {
        error_out = "adb tcpip failed: " + tcpip_res.output;
        return std::nullopt;
    }

    platform::sleep_precise(std::chrono::milliseconds{350});

    const std::string target = *ip + ":" + std::to_string(tcp_port);
    const auto conn_res = platform::run_command_capture(
        {adb_exe_.string(), "connect", target},
        std::chrono::milliseconds{6000});
    if (conn_res.exit_code != 0 || conn_res.output.find("connected") == std::string::npos) {
        error_out = "adb connect " + target + " failed: " + conn_res.output;
        return std::nullopt;
    }

    return target;
}

} // namespace works::dreamteam::xiascreen::adb
