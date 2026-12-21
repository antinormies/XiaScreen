#pragma once

#include "session/stream_controls.hpp"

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

// Isolated, loopback-only HTTP/1.1 server dedicated to status and session-specific controls
// for the Android companion. Never exposes the viewer UI, WebSocket upgrades, or media frames.
class StatusHttpServer : public std::enable_shared_from_this<StatusHttpServer> {
public:
    enum class DisconnectOutcome : std::uint8_t {
        Disconnected,
        NoActiveSession,
        SessionMismatch,
        NotSupported,
    };

    struct DisconnectResult {
        DisconnectOutcome outcome = DisconnectOutcome::NotSupported;
        // Optional post-response action executed only after HTTP 200 has been written to the socket.
        std::function<void()> after_response;
    };

    enum class QualityOutcome : std::uint8_t { Accepted, Conflict, Unsupported };
    struct QualityResult {
        QualityOutcome outcome;
        std::function<void(bool written)> after_response;
    };
    using QualityHandler = std::function<QualityResult(std::string_view, session::StreamChoice)>;

    using StatusJsonProvider = std::function<std::string()>;
    using DisconnectHandler = std::function<DisconnectResult(std::string_view session_id)>;

    StatusHttpServer(
        asio::io_context& io,
        StatusJsonProvider build_status_json,
        std::uint16_t port = 0,
        std::chrono::milliseconds request_timeout = std::chrono::milliseconds{3000},
        DisconnectHandler on_disconnect = {},
        QualityHandler on_quality = {});

    [[nodiscard]] bool start(std::string& error_out);
    void stop();

    [[nodiscard]] std::uint16_t bound_port() const noexcept { return bound_port_; }
    [[nodiscard]] std::string_view bound_address() const noexcept { return "127.0.0.1"; }
    [[nodiscard]] std::size_t active_connection_count() const;

    // Internal hooks used by StatusHttpConnection.
    [[nodiscard]] bool try_register_connection(const std::shared_ptr<StatusHttpConnection>& conn);
    void unregister_connection(const StatusHttpConnection* conn);
    [[nodiscard]] std::string status_json() const;
    [[nodiscard]] bool has_disconnect_handler() const noexcept { return static_cast<bool>(on_disconnect_); }
    [[nodiscard]] DisconnectResult handle_disconnect(std::string_view session_id) const;
    [[nodiscard]] std::chrono::milliseconds request_timeout() const noexcept { return request_timeout_; }

private:
    friend class StatusHttpConnection;
    void do_accept();

    StatusJsonProvider build_status_json_;
    DisconnectHandler on_disconnect_;
    QualityHandler on_quality_;
    std::uint16_t requested_port_ = 0;
    std::uint16_t bound_port_ = 0;
    std::chrono::milliseconds request_timeout_;
    asio::ip::tcp::acceptor acceptor_;

    mutable std::mutex mutex_;
    bool stopped_ = false;
    std::vector<std::weak_ptr<StatusHttpConnection>> connections_;
};

} // namespace works::dreamteam::xiascreen::net
