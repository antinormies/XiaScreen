#include "net/http_ws_server.hpp"
#include "embedded_web_client.hpp"
#include "xiascreen/protocol/ws_wire.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <deque>
#include <optional>

namespace works::dreamteam::xiascreen::net {

namespace {

constexpr std::size_t kMaxHttpHeaderBytes = 16U * 1024U;
constexpr std::size_t kMaxQueuedWsFramesPerClient = 64U;

[[nodiscard]] std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

[[nodiscard]] std::string_view trim_ows(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
        s.remove_prefix(1U);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1U);
    }
    return s;
}

struct ParsedHttpRequest {
    std::string method;
    std::string target;
    std::string upgrade;
    std::string ws_key;
    std::string origin;
    std::string host;
    std::string sec_fetch_site;
};

[[nodiscard]] std::optional<ParsedHttpRequest> parse_http_request(std::string_view raw) {
    const std::size_t line_end = raw.find("\r\n");
    if (line_end == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view req_line = raw.substr(0, line_end);
    const std::size_t sp1 = req_line.find(' ');
    if (sp1 == std::string_view::npos) {
        return std::nullopt;
    }
    const std::size_t sp2 = req_line.find(' ', sp1 + 1U);
    if (sp2 == std::string_view::npos) {
        return std::nullopt;
    }

    ParsedHttpRequest req;
    req.method = std::string(req_line.substr(0, sp1));
    req.target = std::string(req_line.substr(sp1 + 1U, sp2 - sp1 - 1U));

    std::size_t pos = line_end + 2U;
    while (pos < raw.size()) {
        const std::size_t next = raw.find("\r\n", pos);
        if (next == std::string_view::npos || next == pos) {
            break;
        }
        const std::string_view line = raw.substr(pos, next - pos);
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos) {
            const std::string name = to_lower_ascii(trim_ows(line.substr(0, colon)));
            const std::string_view val = trim_ows(line.substr(colon + 1U));
            if (name == "upgrade") {
                req.upgrade = to_lower_ascii(val);
            } else if (name == "sec-websocket-key") {
                req.ws_key = std::string(val);
            } else if (name == "origin") {
                req.origin = std::string(val);
            } else if (name == "host") {
                req.host = std::string(val);
            } else if (name == "sec-fetch-site") {
                req.sec_fetch_site = to_lower_ascii(val);
            }
        }
        pos = next + 2U;
    }

    return req;
}

[[nodiscard]] bool is_loopback_address(const asio::ip::address& addr) noexcept {
    if (addr.is_loopback()) {
        return true;
    }
    if (addr.is_v6()) {
        const auto v6 = addr.to_v6();
        if (v6.is_v4_mapped()) {
            return asio::ip::make_address_v4(asio::ip::v4_mapped, v6).is_loopback();
        }
    }
    return false;
}

[[nodiscard]] bool is_valid_loopback_host(std::string_view host_hdr, std::uint16_t bound_port) {
    if (host_hdr.empty()) {
        return false;
    }
    const std::string lower = to_lower_ascii(host_hdr);
    const std::string port_suffix = ":" + std::to_string(bound_port);
    return lower == "127.0.0.1" || lower == ("127.0.0.1" + port_suffix) ||
           lower == "localhost" || lower == ("localhost" + port_suffix) ||
           lower == "[::1]" || lower == ("[::1]" + port_suffix);
}

[[nodiscard]] bool is_same_origin(std::string_view origin, std::string_view host_hdr) {
    if (origin.empty()) {
        return true;
    }
    if (host_hdr.empty()) {
        return false;
    }
    const std::string lower_origin = to_lower_ascii(origin);
    const std::string lower_host = to_lower_ascii(host_hdr);
    return lower_origin == ("http://" + lower_host) || lower_origin == ("https://" + lower_host);
}

[[nodiscard]] std::string build_http_response(
    std::string_view status,
    std::string_view content_type,
    std::string_view body,
    bool strict_admin_headers = false) {
    std::string resp;
    resp.reserve(body.size() + 384U);
    resp.append("HTTP/1.1 ");
    resp.append(status);
    resp.append("\r\nContent-Type: ");
    resp.append(content_type);
    resp.append("\r\nContent-Length: ");
    resp.append(std::to_string(body.size()));
    resp.append("\r\nCache-Control: no-store");
    if (strict_admin_headers) {
        resp.append(
            "\r\nX-Content-Type-Options: nosniff"
            "\r\nX-Frame-Options: DENY"
            "\r\nReferrer-Policy: no-referrer"
            "\r\nContent-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data:; connect-src 'self'; frame-ancestors 'none'");
    }
    resp.append("\r\nConnection: close\r\n\r\n");
    resp.append(body);
    return resp;
}

} // namespace

class WsClientSession : public std::enable_shared_from_this<WsClientSession> {
public:
    WsClientSession(asio::ip::tcp::socket socket, std::shared_ptr<HttpWsServer> server)
        : socket_(std::move(socket)),
          strand_(asio::make_strand(socket_.get_executor())),
          server_(std::move(server)) {}

    void start_http() {
        std::error_code ec;
        socket_.set_option(asio::ip::tcp::no_delay(true), ec);
        read_http_headers();
    }

    void enqueue_frame(std::shared_ptr<const std::vector<std::byte>> ws_frame, bool droppable_delta) {
        auto self = shared_from_this();
        asio::post(strand_, [this, self, frame = std::move(ws_frame), droppable_delta]() mutable {
            if (closed_) {
                return;
            }
            if (droppable_delta && write_queue_.size() >= kMaxQueuedWsFramesPerClient) {
                return; // Keep slow viewer from inflating latency or memory
            }
            // Never evict write_queue_.front() while an async_write is in flight on it;
            // evict the oldest *pending* queued frame (index 1) instead.
            if (write_queue_.size() >= kMaxQueuedWsFramesPerClient * 2U) {
                if (writing_ && write_queue_.size() > 1U) {
                    write_queue_.erase(write_queue_.begin() + 1);
                } else if (!writing_ && !write_queue_.empty()) {
                    write_queue_.pop_front();
                }
            }
            write_queue_.push_back(std::move(frame));
            if (!writing_) {
                do_write_next();
            }
        });
    }

    void close() {
        auto self = shared_from_this();
        asio::post(strand_, [this, self]() {
            if (closed_) {
                return;
            }
            closed_ = true;
            std::error_code ec;
            socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
            socket_.close(ec);
            if (upgraded_) {
                server_->unregister_ws_client(this);
            }
        });
    }

private:
    void read_http_headers() {
        auto self = shared_from_this();
        socket_.async_read_some(
            asio::buffer(read_chunk_.data(), read_chunk_.size()),
            asio::bind_executor(strand_, [this, self](std::error_code ec, std::size_t n) {
                if (ec || closed_) {
                    return;
                }
                http_buf_.append(reinterpret_cast<const char*>(read_chunk_.data()), n);
                const std::size_t header_end = http_buf_.find("\r\n\r\n");
                if (header_end == std::string::npos) {
                    if (http_buf_.size() > kMaxHttpHeaderBytes) {
                        send_http_and_close(build_http_response("431 Request Header Fields Too Large", "text/plain", "Headers too large"));
                        return;
                    }
                    read_http_headers();
                    return;
                }

                const auto parsed = parse_http_request(std::string_view(http_buf_.data(), header_end + 4U));
                if (!parsed.has_value()) {
                    send_http_and_close(build_http_response("400 Bad Request", "text/plain", "Malformed HTTP request"));
                    return;
                }

                std::string_view path = parsed->target;
                std::string_view query;
                if (const std::size_t q = path.find('?'); q != std::string_view::npos) {
                    query = path.substr(q + 1U);
                    path = path.substr(0, q);
                }

                if (path == "/ws" && parsed->upgrade == "websocket" && !parsed->ws_key.empty()) {
                    // Block Cross-Site WebSocket Hijacking (CSWSH) from unrelated web origins.
                    if (!parsed->origin.empty()) {
                        if (!is_same_origin(parsed->origin, parsed->host)) {
                            send_http_and_close(
                                build_http_response("403 Forbidden", "text/plain", "Cross-origin WebSocket rejected", true));
                            return;
                        }
                        if (!parsed->sec_fetch_site.empty() &&
                            parsed->sec_fetch_site != "same-origin" &&
                            parsed->sec_fetch_site != "none") {
                            send_http_and_close(
                                build_http_response("403 Forbidden", "text/plain", "Cross-site WebSocket rejected", true));
                            return;
                        }
                    }
                    std::error_code remote_ec;
                    const auto remote_ep = socket_.remote_endpoint(remote_ec);
                    if (!remote_ec && is_loopback_address(remote_ep.address()) &&
                        !parsed->origin.empty() &&
                        !is_valid_loopback_host(parsed->host, server_->bound_port())) {
                        send_http_and_close(
                            build_http_response("403 Forbidden", "text/plain", "Invalid WebSocket Host header", true));
                        return;
                    }
                    const std::string accept = protocol::compute_ws_accept_key(parsed->ws_key);
                    std::string upgrade_resp =
                        "HTTP/1.1 101 Switching Protocols\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Accept: " +
                        accept + "\r\n\r\n";

                    // Preserve any pipelined WebSocket bytes that arrived right after HTTP headers.
                    const std::size_t trailing_start = header_end + 4U;
                    if (trailing_start < http_buf_.size()) {
                        const std::size_t trailing_len = http_buf_.size() - trailing_start;
                        ws_rx_buf_.resize(trailing_len);
                        std::memcpy(ws_rx_buf_.data(), http_buf_.data() + trailing_start, trailing_len);
                    }
                    http_buf_.clear();
                    http_buf_.shrink_to_fit();

                    auto resp_bytes = std::make_shared<std::vector<std::byte>>(upgrade_resp.size());
                    std::memcpy(resp_bytes->data(), upgrade_resp.data(), upgrade_resp.size());

                    asio::async_write(
                        socket_,
                        asio::buffer(resp_bytes->data(), resp_bytes->size()),
                        asio::bind_executor(strand_, [this, self, resp_bytes](std::error_code write_ec, std::size_t) {
                            if (write_ec || closed_) {
                                return;
                            }
                            upgraded_ = true;
                            server_->register_ws_client(self);
                            process_ws_rx_buffer();
                            if (!closed_) {
                                read_ws_frames();
                            }
                        }));
                    return;
                }

                auto is_local_admin_allowed = [&](bool require_post_csrf) -> bool {
                    std::error_code remote_ec;
                    const auto remote_ep = socket_.remote_endpoint(remote_ec);
                    if (remote_ec || !is_loopback_address(remote_ep.address())) {
                        return false;
                    }
                    if (!is_valid_loopback_host(parsed->host, server_->bound_port())) {
                        return false;
                    }
                    if (!parsed->origin.empty() && !is_same_origin(parsed->origin, parsed->host)) {
                        return false;
                    }
                    if (require_post_csrf && !parsed->sec_fetch_site.empty() &&
                        parsed->sec_fetch_site != "same-origin" &&
                        parsed->sec_fetch_site != "none") {
                        return false;
                    }
                    return true;
                };

                if (parsed->method == "POST" && path.starts_with("/api/pair/")) {
                    if (!is_local_admin_allowed(true)) {
                        send_http_and_close(
                            build_http_response("403 Forbidden", "text/plain", "Local loopback origin required", true));
                        return;
                    }
                    const std::string_view action = path.substr(std::string_view("/api/pair/").size());
                    std::string_view id_param;
                    if (query.starts_with("id=")) {
                        id_param = query.substr(3U);
                        if (const std::size_t amp = id_param.find('&'); amp != std::string_view::npos) {
                            id_param = id_param.substr(0, amp);
                        }
                    }
                    if (const auto res = server_->handle_pair_action(action, id_param); res.has_value()) {
                        send_http_and_close(
                            build_http_response(res->first, "application/json; charset=utf-8", res->second, true));
                    } else {
                        send_http_and_close(build_http_response("404 Not Found", "text/plain", "Pairing unavailable", true));
                    }
                    return;
                }

                if (parsed->method != "GET") {
                    send_http_and_close(build_http_response("405 Method Not Allowed", "text/plain", "GET required"));
                    return;
                }

                if (path == "/" || path == "/index.html" || path == "/obs") {
                    send_http_and_close(
                        build_http_response("200 OK", "text/html; charset=utf-8", embedded::index_html()));
                    return;
                }

                if (path == "/health") {
                    send_http_and_close(
                        build_http_response("200 OK", "application/json; charset=utf-8", server_->health_json()));
                    return;
                }

                if (path == "/pair") {
                    if (!is_local_admin_allowed(false)) {
                        send_http_and_close(
                            build_http_response("403 Forbidden", "text/plain", "Pairing UI is local-loopback only", true));
                        return;
                    }
                    if (const auto html = server_->pair_html(); html.has_value()) {
                        send_http_and_close(build_http_response("200 OK", "text/html; charset=utf-8", *html, true));
                    } else {
                        send_http_and_close(build_http_response("404 Not Found", "text/plain", "Direct pairing disabled in ADB mode", true));
                    }
                    return;
                }

                if (path == "/api/pair/status") {
                    if (!is_local_admin_allowed(false)) {
                        send_http_and_close(
                            build_http_response("403 Forbidden", "text/plain", "Pairing API is local-loopback only", true));
                        return;
                    }
                    if (const auto json = server_->pair_json(); json.has_value()) {
                        send_http_and_close(build_http_response("200 OK", "application/json; charset=utf-8", *json, true));
                    } else {
                        send_http_and_close(build_http_response("404 Not Found", "text/plain", "Direct pairing disabled in ADB mode", true));
                    }
                    return;
                }

                send_http_and_close(build_http_response("404 Not Found", "text/plain", "Not Found"));
            }));
    }

    void send_http_and_close(std::string response) {
        auto self = shared_from_this();
        auto shared_resp = std::make_shared<std::string>(std::move(response));
        asio::async_write(
            socket_,
            asio::buffer(shared_resp->data(), shared_resp->size()),
            asio::bind_executor(strand_, [this, self, shared_resp](std::error_code, std::size_t) {
                std::error_code ec;
                socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
                socket_.close(ec);
                closed_ = true;
            }));
    }

    void read_ws_frames() {
        auto self = shared_from_this();
        socket_.async_read_some(
            asio::buffer(read_chunk_.data(), read_chunk_.size()),
            asio::bind_executor(strand_, [this, self](std::error_code ec, std::size_t n) {
                if (ec || closed_) {
                    close();
                    return;
                }
                const std::size_t old_size = ws_rx_buf_.size();
                ws_rx_buf_.resize(old_size + n);
                std::memcpy(ws_rx_buf_.data() + old_size, read_chunk_.data(), n);
                process_ws_rx_buffer();
                if (!closed_) {
                    read_ws_frames();
                }
            }));
    }

    void process_ws_rx_buffer() {
        while (!ws_rx_buf_.empty() && !closed_) {
            auto res = protocol::decode_ws_frame(ws_rx_buf_);
            if (res.protocol_error) {
                close();
                return;
            }
            if (res.bytes_consumed == 0U || !res.frame.has_value()) {
                return;
            }

            const auto frame = std::move(*res.frame);
            ws_rx_buf_.erase(
                ws_rx_buf_.begin(),
                ws_rx_buf_.begin() + static_cast<std::ptrdiff_t>(res.bytes_consumed));

            if (frame.opcode == protocol::WsOpcode::Close) {
                close();
                return;
            }
            if (frame.opcode == protocol::WsOpcode::Ping) {
                auto pong = std::make_shared<std::vector<std::byte>>(
                    protocol::encode_ws_server_frame(protocol::WsOpcode::Pong, frame.payload));
                enqueue_frame(std::move(pong), false);
                continue;
            }
            if (frame.opcode == protocol::WsOpcode::Text) {
                const std::string_view text(
                    reinterpret_cast<const char*>(frame.payload.data()),
                    frame.payload.size());
                server_->handle_client_text(text);
            }
        }
    }

    void do_write_next() {
        if (closed_ || write_queue_.empty()) {
            writing_ = false;
            return;
        }
        writing_ = true;
        auto self = shared_from_this();
        auto front = write_queue_.front();
        asio::async_write(
            socket_,
            asio::buffer(front->data(), front->size()),
            asio::bind_executor(strand_, [this, self, front](std::error_code ec, std::size_t) {
                if (ec || closed_) {
                    close();
                    return;
                }
                if (!write_queue_.empty()) {
                    write_queue_.pop_front();
                }
                do_write_next();
            }));
    }

    asio::ip::tcp::socket socket_;
    asio::strand<asio::any_io_executor> strand_;
    std::shared_ptr<HttpWsServer> server_;
    std::array<std::byte, 4096> read_chunk_{};
    std::string http_buf_;
    std::vector<std::byte> ws_rx_buf_;
    std::deque<std::shared_ptr<const std::vector<std::byte>>> write_queue_;
    bool writing_ = false;
    bool upgraded_ = false;
    bool closed_ = false;
};

HttpWsServer::HttpWsServer(
    asio::io_context& io,
    std::string host,
    std::uint16_t port,
    HttpWsCallbacks callbacks)
    : host_(std::move(host)),
      requested_port_(port),
      callbacks_(std::move(callbacks)),
      acceptor_(io) {}

bool HttpWsServer::start(std::string& error_out) {
    std::error_code ec;
    const auto addr = asio::ip::make_address(host_, ec);
    if (ec) {
        error_out = "Invalid bind host '" + host_ + "': " + ec.message();
        return false;
    }

    const asio::ip::tcp::endpoint ep(addr, requested_port_);
    acceptor_.open(ep.protocol(), ec);
    if (ec) {
        error_out = "Failed to open listener socket: " + ec.message();
        return false;
    }

    acceptor_.set_option(asio::ip::tcp::acceptor::reuse_address(true), ec);
    acceptor_.bind(ep, ec);
    if (ec) {
        error_out = "Failed to bind " + host_ + ":" + std::to_string(requested_port_) + ": " + ec.message();
        return false;
    }

    acceptor_.listen(asio::socket_base::max_listen_connections, ec);
    if (ec) {
        error_out = "Failed to listen: " + ec.message();
        return false;
    }

    bound_port_ = acceptor_.local_endpoint(ec).port();
    stopped_ = false;
    do_accept();
    return true;
}

void HttpWsServer::stop() {
    stopped_ = true;
    std::error_code ec;
    acceptor_.close(ec);

    std::vector<std::shared_ptr<WsClientSession>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& weak : clients_) {
            if (auto sp = weak.lock()) {
                active.push_back(std::move(sp));
            }
        }
        clients_.clear();
        client_count_approx_.store(0U, std::memory_order_relaxed);
    }
    for (auto& c : active) {
        c->close();
    }
}

void HttpWsServer::do_accept() {
    if (stopped_) {
        return;
    }
    auto self = shared_from_this();
    acceptor_.async_accept([this, self](std::error_code ec, asio::ip::tcp::socket peer) {
        if (stopped_) {
            return;
        }
        if (!ec) {
            auto session = std::make_shared<WsClientSession>(std::move(peer), self);
            session->start_http();
        }
        do_accept();
    });
}

std::size_t HttpWsServer::client_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t count = 0;
    for (const auto& weak : clients_) {
        if (!weak.expired()) {
            ++count;
        }
    }
    return count;
}

void HttpWsServer::set_cached_status_json(std::string status_json) {
    auto ws_frame = std::make_shared<std::vector<std::byte>>(protocol::encode_ws_text_frame(status_json));
    std::vector<std::shared_ptr<WsClientSession>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cached_status_ws_ = ws_frame;
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (auto sp = it->lock()) {
                active.push_back(std::move(sp));
                ++it;
            } else {
                it = clients_.erase(it);
            }
        }
    }
    for (auto& c : active) {
        c->enqueue_frame(ws_frame, false);
    }
}

void HttpWsServer::set_cached_geometry_frame(std::vector<std::byte> envelope_bytes) {
    auto ws_frame = std::make_shared<std::vector<std::byte>>(
        protocol::encode_ws_server_frame(protocol::WsOpcode::Binary, envelope_bytes));
    std::vector<std::shared_ptr<WsClientSession>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cached_geometry_ws_ = ws_frame;
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (auto sp = it->lock()) {
                active.push_back(std::move(sp));
                ++it;
            } else {
                it = clients_.erase(it);
            }
        }
    }
    for (auto& c : active) {
        c->enqueue_frame(ws_frame, false);
    }
}

void HttpWsServer::set_cached_video_config_frame(std::vector<std::byte> envelope_bytes) {
    auto ws_frame = std::make_shared<std::vector<std::byte>>(
        protocol::encode_ws_server_frame(protocol::WsOpcode::Binary, envelope_bytes));
    std::vector<std::shared_ptr<WsClientSession>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cached_video_config_ws_ = ws_frame;
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (auto sp = it->lock()) {
                active.push_back(std::move(sp));
                ++it;
            } else {
                it = clients_.erase(it);
            }
        }
    }
    for (auto& c : active) {
        c->enqueue_frame(ws_frame, false);
    }
}

void HttpWsServer::set_cached_audio_config_frame(std::vector<std::byte> envelope_bytes) {
    auto ws_frame = std::make_shared<std::vector<std::byte>>(
        protocol::encode_ws_server_frame(protocol::WsOpcode::Binary, envelope_bytes));
    std::vector<std::shared_ptr<WsClientSession>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cached_audio_config_ws_ = ws_frame;
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (auto sp = it->lock()) {
                active.push_back(std::move(sp));
                ++it;
            } else {
                it = clients_.erase(it);
            }
        }
    }
    for (auto& c : active) {
        c->enqueue_frame(ws_frame, false);
    }
}

void HttpWsServer::clear_stream_caches() {
    std::lock_guard<std::mutex> lock(mutex_);
    cached_geometry_ws_.reset();
    cached_video_config_ws_.reset();
    cached_audio_config_ws_.reset();
}

void HttpWsServer::broadcast_binary_envelope(
    std::span<const std::byte> envelope_bytes,
    bool droppable_delta) {
    if (!has_clients()) {
        return;
    }

    std::vector<std::shared_ptr<WsClientSession>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (clients_.empty()) {
            client_count_approx_.store(0U, std::memory_order_relaxed);
            return;
        }
        active.reserve(clients_.size());
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (auto sp = it->lock()) {
                active.push_back(std::move(sp));
                ++it;
            } else {
                it = clients_.erase(it);
            }
        }
        client_count_approx_.store(active.size(), std::memory_order_relaxed);
    }

    if (active.empty()) {
        return;
    }

    auto ws_frame = std::make_shared<std::vector<std::byte>>(
        protocol::encode_ws_server_frame(protocol::WsOpcode::Binary, envelope_bytes));

    for (auto& c : active) {
        c->enqueue_frame(ws_frame, droppable_delta);
    }
}

void HttpWsServer::broadcast_text(std::string_view text) {
    auto ws_frame = std::make_shared<std::vector<std::byte>>(protocol::encode_ws_text_frame(text));
    std::vector<std::shared_ptr<WsClientSession>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (auto sp = it->lock()) {
                active.push_back(std::move(sp));
                ++it;
            } else {
                it = clients_.erase(it);
            }
        }
    }
    for (auto& c : active) {
        c->enqueue_frame(ws_frame, false);
    }
}

void HttpWsServer::register_ws_client(std::shared_ptr<WsClientSession> client) {
    std::shared_ptr<const std::vector<std::byte>> status_ws;
    std::shared_ptr<const std::vector<std::byte>> geo_ws;
    std::shared_ptr<const std::vector<std::byte>> vcfg_ws;
    std::shared_ptr<const std::vector<std::byte>> acfg_ws;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        clients_.push_back(client);
        client_count_approx_.store(clients_.size(), std::memory_order_relaxed);
        status_ws = cached_status_ws_;
        geo_ws = cached_geometry_ws_;
        vcfg_ws = cached_video_config_ws_;
        acfg_ws = cached_audio_config_ws_;
    }

    // Instantly bootstrap late-joining browser/OBS client with current state + codec headers.
    if (status_ws) {
        client->enqueue_frame(status_ws, false);
    }
    if (geo_ws) {
        client->enqueue_frame(geo_ws, false);
    }
    if (vcfg_ws) {
        client->enqueue_frame(vcfg_ws, false);
    }
    if (acfg_ws) {
        client->enqueue_frame(acfg_ws, false);
    }

    if (callbacks_.on_client_joined) {
        callbacks_.on_client_joined();
    }
}

void HttpWsServer::unregister_ws_client(const WsClientSession* client) {
    std::lock_guard<std::mutex> lock(mutex_);
    clients_.erase(
        std::remove_if(
            clients_.begin(),
            clients_.end(),
            [client](const std::weak_ptr<WsClientSession>& weak) {
                auto sp = weak.lock();
                return !sp || sp.get() == client;
            }),
        clients_.end());
    client_count_approx_.store(clients_.size(), std::memory_order_relaxed);
}

void HttpWsServer::handle_client_text(std::string_view text) {
    if (callbacks_.on_client_text) {
        callbacks_.on_client_text(text);
    }
}

std::string HttpWsServer::health_json() const {
    if (callbacks_.build_health_json) {
        return callbacks_.build_health_json();
    }
    return R"({"ok":true})";
}

std::optional<std::string> HttpWsServer::pair_html() const {
    if (callbacks_.build_pair_html) {
        return callbacks_.build_pair_html();
    }
    return std::nullopt;
}

std::optional<std::string> HttpWsServer::pair_json() const {
    if (callbacks_.build_pair_json) {
        return callbacks_.build_pair_json();
    }
    return std::nullopt;
}

std::optional<std::pair<std::string, std::string>> HttpWsServer::handle_pair_action(
    std::string_view action,
    std::string_view id) const {
    if (callbacks_.on_pair_action) {
        return callbacks_.on_pair_action(action, id);
    }
    return std::nullopt;
}

} // namespace works::dreamteam::xiascreen::net
