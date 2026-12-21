#pragma once

#include <asio.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::net {

class WsClientSession;

struct HttpWsCallbacks {
    std::function<std::string()> build_health_json{};
    std::function<void(std::string_view client_text)> on_client_text{};
    std::function<void()> on_client_joined{};
    std::function<std::string()> build_pair_html{};
    std::function<std::string()> build_pair_json{};
    std::function<std::pair<std::string, std::string>(std::string_view action, std::string_view id)> on_pair_action{};
};

// Lightweight cross-OS HTTP/1.1 + RFC 6455 WebSocket broadcaster built on standalone Asio.
class HttpWsServer : public std::enable_shared_from_this<HttpWsServer> {
public:
    HttpWsServer(
        asio::io_context& io,
        std::string host,
        std::uint16_t port,
        HttpWsCallbacks callbacks);

    [[nodiscard]] bool start(std::string& error_out);
    void stop();

    [[nodiscard]] std::uint16_t bound_port() const noexcept { return bound_port_; }
    [[nodiscard]] std::size_t client_count() const;
    [[nodiscard]] bool has_clients() const noexcept {
        return client_count_approx_.load(std::memory_order_relaxed) > 0U;
    }

    void set_cached_status_json(std::string status_json);
    void set_cached_geometry_frame(std::vector<std::byte> envelope_bytes);
    void set_cached_video_config_frame(std::vector<std::byte> envelope_bytes);
    void set_cached_audio_config_frame(std::vector<std::byte> envelope_bytes);
    void clear_stream_caches();

    void broadcast_binary_envelope(
        std::span<const std::byte> envelope_bytes,
        bool droppable_delta);
    void broadcast_text(std::string_view text);

    // Internal hooks used by WsClientSession.
    void register_ws_client(std::shared_ptr<WsClientSession> client);
    void unregister_ws_client(const WsClientSession* client);
    void handle_client_text(std::string_view text);
    [[nodiscard]] std::string health_json() const;
    [[nodiscard]] std::optional<std::string> pair_html() const;
    [[nodiscard]] std::optional<std::string> pair_json() const;
    [[nodiscard]] std::optional<std::pair<std::string, std::string>> handle_pair_action(
        std::string_view action,
        std::string_view id) const;

private:
    void do_accept();

    std::string host_;
    std::uint16_t requested_port_;
    std::uint16_t bound_port_ = 0;
    HttpWsCallbacks callbacks_;
    asio::ip::tcp::acceptor acceptor_;
    bool stopped_ = false;

    mutable std::mutex mutex_;
    std::vector<std::weak_ptr<WsClientSession>> clients_;
    std::atomic<std::size_t> client_count_approx_{0};
    std::shared_ptr<const std::vector<std::byte>> cached_status_ws_;
    std::shared_ptr<const std::vector<std::byte>> cached_geometry_ws_;
    std::shared_ptr<const std::vector<std::byte>> cached_video_config_ws_;
    std::shared_ptr<const std::vector<std::byte>> cached_audio_config_ws_;
};

} // namespace works::dreamteam::xiascreen::net
