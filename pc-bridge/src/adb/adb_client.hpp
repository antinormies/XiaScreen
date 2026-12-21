#pragma once

#include <asio.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::adb {

struct AdbDevice {
    std::string serial;
    std::string state; // "device", "unauthorized", "offline", etc.
    bool is_tcp = false;
};

struct AdbReverseEntry {
    std::string transport;
    std::string remote;
    std::string local;
};

enum class ReverseSetupStatus : std::uint8_t {
    Mapped,
    Conflict,
    Failed,
};

struct ReverseListResult {
    bool ok = false;
    std::vector<AdbReverseEntry> entries;
    std::string error;
};

// An absent override uses 5037. Invalid explicit values have no endpoint.
[[nodiscard]] std::optional<std::uint16_t> parse_adb_server_port(
    std::optional<std::string_view> override_port) noexcept;
// ADB reports both host:port endpoints and paired wireless debugging service names.
[[nodiscard]] bool is_wireless_serial(std::string_view serial) noexcept;
[[nodiscard]] std::vector<AdbDevice> parse_track_devices_payload(std::string_view payload);
[[nodiscard]] std::optional<AdbDevice> select_preferred_device(
    const std::vector<AdbDevice>& devices,
    bool prefer_tcp = false,
    std::string_view active_serial = {});
[[nodiscard]] std::optional<std::string> parse_ipv4_from_ip_output(std::string_view output);
[[nodiscard]] std::optional<std::string> parse_wifi_ipv4_from_ip_output(std::string_view output);
[[nodiscard]] std::vector<AdbReverseEntry> parse_reverse_list_output(std::string_view output);
[[nodiscard]] std::optional<AdbReverseEntry> find_reverse_mapping(
    const std::vector<AdbReverseEntry>& entries,
    std::string_view remote_spec);

// Watches the loopback ADB server using host:track-devices for instant plug-and-play events.
class AdbDeviceTracker : public std::enable_shared_from_this<AdbDeviceTracker> {
public:
    using DevicesCallback = std::function<void(std::vector<AdbDevice>)>;

    AdbDeviceTracker(
        asio::io_context& io,
        std::filesystem::path adb_executable,
        DevicesCallback on_devices);

    void start();
    void stop();

private:
    void connect_and_track();
    void schedule_retry();
    void read_next_length();
    void read_payload(std::size_t length);

    asio::io_context& io_;
    std::filesystem::path adb_exe_;
    DevicesCallback on_devices_;
    const std::optional<std::uint16_t> server_port_;
    asio::ip::tcp::socket socket_;
    asio::steady_timer retry_timer_;
    bool stopped_ = false;
    bool tried_start_server_ = false;
    std::array<char, 4> len_buf_{};
    std::string payload_buf_;
};

// Synchronous ADB management helpers (run off the media hot path during connect/switch).
class AdbCommands {
public:
    explicit AdbCommands(std::filesystem::path adb_executable);

    [[nodiscard]] bool ensure_server_started() const;
    [[nodiscard]] bool push_file(
        std::string_view serial,
        const std::filesystem::path& local_path,
        std::string_view remote_path,
        std::string& error_out) const;
    [[nodiscard]] bool setup_reverse(
        std::string_view serial,
        std::string_view abstract_socket_name,
        std::uint16_t local_port,
        std::string& error_out) const;
    void remove_reverse(std::string_view serial, std::string_view abstract_socket_name) const;
    [[nodiscard]] ReverseSetupStatus setup_tcp_reverse_no_rebind(
        std::string_view serial,
        std::uint16_t remote_port,
        std::uint16_t local_port,
        std::string& error_out) const;
    [[nodiscard]] ReverseListResult list_reverses(std::string_view serial) const;
    [[nodiscard]] bool remove_tcp_reverse(
        std::string_view serial,
        std::uint16_t remote_port,
        std::string& error_out) const;
    [[nodiscard]] std::optional<std::string> query_device_hardware_serial(std::string_view serial) const;
    [[nodiscard]] std::optional<std::string> query_device_wifi_ip(std::string_view serial) const;
    [[nodiscard]] std::optional<std::string> switch_device_to_wifi(
        std::string_view serial,
        std::uint16_t tcp_port,
        std::string& error_out) const;

    [[nodiscard]] const std::filesystem::path& executable() const noexcept { return adb_exe_; }

private:
    std::filesystem::path adb_exe_;
};

} // namespace works::dreamteam::xiascreen::adb
