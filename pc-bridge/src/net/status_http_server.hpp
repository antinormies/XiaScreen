#pragma once

#include <asio.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::net {

class StatusHttpConnection;

// Isolated, read-only, loopback-only HTTP/1.1 server dedicated to GET /status for the Android companion.
// Never exposes the viewer UI, WebSocket upgrades, media frames, or control commands.
class StatusHttpServer : public std::enable_shared_from_this<StatusHttpServer> {
public:
    using StatusJsonProvider = std::function<std::string()>;

    StatusHttpServer(
        asio::io_context& io,
        StatusJsonProvider build_status_json,
        std::uint16_t port = 0,
        std::chrono::milliseconds request_timeout = std::chrono::milliseconds{3000});

    [[nodiscard]] bool start(std::string& error_out);
    void stop();

    [[nodiscard]] std::uint16_t bound_port() const noexcept { return bound_port_; }
    [[nodiscard]] std::string_view bound_address() const noexcept { return "127.0.0.1"; }
    [[nodiscard]] std::size_t active_connection_count() const;

    // Internal hooks used by StatusHttpConnection.
    [[nodiscard]] bool try_register_connection(const std::shared_ptr<StatusHttpConnection>& conn);
    void unregister_connection(const StatusHttpConnection* conn);
    [[nodiscard]] std::string status_json() const;
    [[nodiscard]] std::chrono::milliseconds request_timeout() const noexcept { return request_timeout_; }

private:
    void do_accept();

    StatusJsonProvider build_status_json_;
    std::uint16_t requested_port_ = 0;
    std::uint16_t bound_port_ = 0;
    std::chrono::milliseconds request_timeout_;
    asio::ip::tcp::acceptor acceptor_;

    mutable std::mutex mutex_;
    bool stopped_ = false;
    std::vector<std::weak_ptr<StatusHttpConnection>> connections_;
};

} // namespace works::dreamteam::xiascreen::net
