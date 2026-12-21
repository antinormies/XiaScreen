#include "adb/adb_client.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <sstream>

namespace works::dreamteam::xiascreen::adb {

namespace {

constexpr std::uint16_t kAdbDefaultServerPort = 5037;

[[nodiscard]] std::optional<std::uint16_t> configured_adb_server_port() {
#if defined(_MSC_VER)
    char* raw_port = nullptr;
    std::size_t length = 0;
    const auto copied = _dupenv_s(&raw_port, &length, "ANDROID_ADB_SERVER_PORT");
    const std::unique_ptr<char, decltype(&std::free)> value(raw_port, &std::free);
    if (copied != 0) {
        return std::nullopt;
    }
    const char* port = value.get();
#else
    const char* port = std::getenv("ANDROID_ADB_SERVER_PORT");
#endif
    return parse_adb_server_port(port ? std::optional<std::string_view>(port) : std::nullopt);
}

[[nodiscard]] bool is_adb_socket_spec(std::string_view token) noexcept {
    static constexpr std::array<std::string_view, 6> kPrefixes = {
        "tcp:",
        "localabstract:",
        "localreserved:",
        "localfilesystem:",
        "vsock:",
        "acceptfd:",
    };
    for (const std::string_view prefix : kPrefixes) {
        if (token.size() > prefix.size() && token.substr(0, prefix.size()) == prefix) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::string to_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (const char ch : input) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

[[nodiscard]] std::vector<std::string_view> split_whitespace(std::string_view line) {
    std::vector<std::string_view> tokens;
    std::size_t pos = 0;
    while (pos < line.size()) {
        const std::size_t start = line.find_first_not_of(" \t", pos);
        if (start == std::string_view::npos) {
            break;
        }
        const std::size_t end = line.find_first_of(" \t", start);
        if (end == std::string_view::npos) {
            tokens.push_back(line.substr(start));
            break;
        }
        tokens.push_back(line.substr(start, end - start));
        pos = end;
    }
    return tokens;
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

std::optional<std::uint16_t> parse_adb_server_port(std::optional<std::string_view> override_port) noexcept {
    if (!override_port) {
        return kAdbDefaultServerPort;
    }
    const auto text = *override_port;
    // Older ADB versions treat a leading zero as octal. Accept canonical decimal ports.
    if (text.empty() || text.front() == '0') {
        return std::nullopt;
    }
    std::uint16_t port = 0;
    const char* const end = text.data() + text.size();
    const auto [parsed, ec] = std::from_chars(text.data(), end, port);
    if (ec != std::errc{} || parsed != end) {
        return std::nullopt;
    }
    return port;
}

bool is_wireless_serial(std::string_view serial) noexcept {
    if (serial.find(':') != std::string_view::npos) {
        return true;
    }
    if (serial.ends_with('.')) {
        serial.remove_suffix(1);
    }
    constexpr std::string_view local = ".local";
    if (serial.ends_with(local)) {
        serial.remove_suffix(local.size());
    }
    return serial.ends_with("._adb-tls-connect._tcp") || serial.ends_with("._adb._tcp");
}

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
        if (sep == std::string_view::npos || sep == 0U) {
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
            .is_tcp = is_wireless_serial(serial),
        });
    }
    return devices;
}

std::optional<AdbDevice> select_preferred_device(
    const std::vector<AdbDevice>& devices,
    bool prefer_tcp,
    std::string_view active_serial) {
    // ADB can reorder the snapshot on every update. Keep the current session on ties.
    for (const bool wireless : {prefer_tcp, !prefer_tcp}) {
        const AdbDevice* first = nullptr;
        for (const auto& d : devices) {
            if (d.state != "device" || d.serial.empty() || d.is_tcp != wireless) {
                continue;
            }
            if (d.serial == active_serial) {
                return d;
            }
            if (!first) {
                first = &d;
            }
        }
        if (first) {
            return *first;
        }
    }
    return std::nullopt;
}

namespace {

[[nodiscard]] bool is_wifi_or_lan_interface(std::string_view iface) noexcept {
    return iface.starts_with("wlan") ||
           iface.starts_with("swlan") ||
           iface.starts_with("ap") ||
           iface.starts_with("wifi") ||
           iface.starts_with("eth") ||
           iface.starts_with("rndis") ||
           iface.starts_with("usb");
}

[[nodiscard]] bool is_cellular_or_loopback_interface(std::string_view iface) noexcept {
    return iface == "lo" ||
           iface.starts_with("ccmni") ||
           iface.starts_with("rmnet") ||
           iface.starts_with("pdp") ||
           iface.starts_with("wwan") ||
           iface.starts_with("tun") ||
           iface.starts_with("dummy");
}

[[nodiscard]] std::optional<std::string_view> extract_line_interface(std::string_view line) noexcept {
    // Handles both `ip -o -4 addr` ("24: wlan0 inet ...") and `ip route` ("... dev wlan0 ...").
    const auto tokens = split_whitespace(line);
    for (std::size_t i = 0; i + 1U < tokens.size(); ++i) {
        if (tokens[i] == "dev") {
            return tokens[i + 1U];
        }
    }
    if (tokens.size() >= 3U && !tokens[0].empty() && tokens[0].back() == ':') {
        std::string_view name = tokens[1];
        if (const std::size_t at = name.find('@'); at != std::string_view::npos) {
            name = name.substr(0, at);
        }
        return name;
    }
    return std::nullopt;
}

} // namespace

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

std::optional<std::string> parse_wifi_ipv4_from_ip_output(std::string_view output) {
    std::optional<std::string> fallback;
    std::size_t pos = 0;
    while (pos < output.size()) {
        std::size_t eol = output.find('\n', pos);
        if (eol == std::string_view::npos) {
            eol = output.size();
        }
        std::string_view line = output.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1U);
        }
        pos = (eol < output.size()) ? (eol + 1U) : output.size();

        if (line.empty()) {
            continue;
        }

        const auto iface = extract_line_interface(line);
        if (iface.has_value() && is_cellular_or_loopback_interface(*iface)) {
            continue;
        }

        const auto ip = parse_ipv4_from_ip_output(line);
        if (!ip.has_value()) {
            continue;
        }
        if (iface.has_value() && is_wifi_or_lan_interface(*iface)) {
            return ip;
        }
        if (!fallback.has_value()) {
            fallback = ip;
        }
    }
    return fallback;
}

std::vector<AdbReverseEntry> parse_reverse_list_output(std::string_view output) {
    std::vector<AdbReverseEntry> entries;
    std::size_t pos = 0;
    while (pos < output.size()) {
        std::size_t eol = output.find('\n', pos);
        if (eol == std::string_view::npos) {
            eol = output.size();
        }
        std::string_view line = output.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1U);
        }
        pos = (eol < output.size()) ? (eol + 1U) : output.size();

        if (line.empty()) {
            continue;
        }
        const auto tokens = split_whitespace(line);
        if (tokens.size() >= 3U && is_adb_socket_spec(tokens[1]) && is_adb_socket_spec(tokens[2])) {
            entries.push_back(AdbReverseEntry{
                .transport = std::string(tokens[0]),
                .remote = std::string(tokens[1]),
                .local = std::string(tokens[2]),
            });
        } else if (tokens.size() == 2U && is_adb_socket_spec(tokens[0]) && is_adb_socket_spec(tokens[1])) {
            entries.push_back(AdbReverseEntry{
                .transport = {},
                .remote = std::string(tokens[0]),
                .local = std::string(tokens[1]),
            });
        }
    }
    return entries;
}

std::optional<AdbReverseEntry> find_reverse_mapping(
    const std::vector<AdbReverseEntry>& entries,
    std::string_view remote_spec) {
    for (const auto& entry : entries) {
        if (entry.remote == remote_spec) {
            return entry;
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
      server_port_(configured_adb_server_port()),
      socket_(io),
      retry_timer_(io) {}

void AdbDeviceTracker::start() {
    if (!server_port_) {
        std::cerr << "[xiascreen] Invalid ANDROID_ADB_SERVER_PORT. "
                     "Use a decimal port from 1 to 65535 without leading zeros. ADB tracking is disabled.\n";
        return;
    }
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

    const asio::ip::tcp::endpoint ep(asio::ip::address_v4::loopback(), *server_port_);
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

ReverseSetupStatus AdbCommands::setup_tcp_reverse_no_rebind(
    std::string_view serial,
    std::uint16_t remote_port,
    std::uint16_t local_port,
    std::string& error_out) const {
    error_out.clear();
    const auto res = platform::run_command_capture(
        {
            adb_exe_.string(),
            "-s",
            std::string(serial),
            "reverse",
            "--no-rebind",
            "tcp:" + std::to_string(remote_port),
            "tcp:" + std::to_string(local_port),
        },
        std::chrono::milliseconds{3000});
    if (res.exit_code == 0) {
        return ReverseSetupStatus::Mapped;
    }

    error_out = res.output;
    const std::string lower = to_lower_ascii(res.output);
    if (lower.find("cannot rebind") != std::string::npos) {
        return ReverseSetupStatus::Conflict;
    }
    return ReverseSetupStatus::Failed;
}

ReverseListResult AdbCommands::list_reverses(std::string_view serial) const {
    const auto res = platform::run_command_capture(
        {
            adb_exe_.string(),
            "-s",
            std::string(serial),
            "reverse",
            "--list",
        },
        std::chrono::milliseconds{2500});
    if (res.exit_code != 0) {
        return ReverseListResult{
            .ok = false,
            .entries = {},
            .error = res.output,
        };
    }
    return ReverseListResult{
        .ok = true,
        .entries = parse_reverse_list_output(res.output),
        .error = {},
    };
}

bool AdbCommands::remove_tcp_reverse(
    std::string_view serial,
    std::uint16_t remote_port,
    std::string& error_out) const {
    error_out.clear();
    const auto res = platform::run_command_capture(
        {
            adb_exe_.string(),
            "-s",
            std::string(serial),
            "reverse",
            "--remove",
            "tcp:" + std::to_string(remote_port),
        },
        std::chrono::milliseconds{2500});
    if (res.exit_code != 0) {
        error_out = res.output;
        return false;
    }
    return true;
}

std::optional<std::string> AdbCommands::query_device_hardware_serial(std::string_view serial) const {
    if (serial.empty()) {
        return std::nullopt;
    }
    const auto res = platform::run_command_capture(
        {adb_exe_.string(), "-s", std::string(serial), "shell", "getprop", "ro.serialno"},
        std::chrono::milliseconds{1500});
    if (res.exit_code != 0) {
        return std::nullopt;
    }
    std::string_view out(res.output);
    while (!out.empty() && (out.front() == ' ' || out.front() == '\t' || out.front() == '\r' || out.front() == '\n')) {
        out.remove_prefix(1U);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t' || out.back() == '\r' || out.back() == '\n')) {
        out.remove_suffix(1U);
    }
    if (out.empty() || out.find_first_of("\r\n\t ") != std::string_view::npos) {
        return std::nullopt;
    }
    return std::string(out);
}

std::optional<std::string> AdbCommands::query_device_wifi_ip(std::string_view serial) const {
    // Check all IPv4 interfaces first and prefer Wi-Fi / Hotspot LAN interfaces (wlan0, swlan0, ap0)
    // while ignoring cellular mobile data interfaces (ccmni*, rmnet*).
    const auto addr_res = platform::run_command_capture(
        {adb_exe_.string(), "-s", std::string(serial), "shell", "ip", "-o", "-4", "addr", "show"},
        std::chrono::milliseconds{4000});
    if (addr_res.exit_code == 0) {
        if (const auto ip = parse_wifi_ipv4_from_ip_output(addr_res.output); ip.has_value()) {
            return ip;
        }
    }
    const auto route_res = platform::run_command_capture(
        {adb_exe_.string(), "-s", std::string(serial), "shell", "ip", "route"},
        std::chrono::milliseconds{4000});
    if (route_res.exit_code == 0) {
        return parse_wifi_ipv4_from_ip_output(route_res.output);
    }
    return std::nullopt;
}

std::optional<std::string> AdbCommands::switch_device_to_wifi(
    std::string_view serial,
    std::uint16_t tcp_port,
    std::string& error_out) const {
    const auto ip = query_device_wifi_ip(serial);
    if (!ip.has_value()) {
        error_out = "Phone is not connected to Wi-Fi (no wlan0/hotspot IPv4 found; cellular data cannot be used for LAN ADB). Connect the phone to the same Wi-Fi network as this PC and retry.";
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
