#include "net/status_http_server.hpp"
#include "status/companion_status.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <optional>
#include <utility>

namespace works::dreamteam::xiascreen::net {

namespace {

constexpr std::size_t kMaxStatusHttpHeaderBytes = 8U * 1024U;
constexpr std::size_t kMaxConcurrentStatusConnections = 32U;
constexpr std::size_t kMaxSessionHeaderBytes = 128U;

[[nodiscard]] std::string to_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (const char ch : input) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

[[nodiscard]] std::string_view trim_ows(std::string_view input) noexcept {
    while (!input.empty() && (input.front() == ' ' || input.front() == '\t' || input.front() == '\r')) {
        input.remove_prefix(1U);
    }
    while (!input.empty() && (input.back() == ' ' || input.back() == '\t' || input.back() == '\r')) {
        input.remove_suffix(1U);
    }
    return input;
}

[[nodiscard]] bool is_valid_session_token(std::string_view token) noexcept {
    if (token.empty() || token.size() > kMaxSessionHeaderBytes) {
        return false;
    }
    for (const char ch : token) {
        const auto uc = static_cast<unsigned char>(ch);
        if (uc <= 0x20U || uc >= 0x7FU) {
            return false;
        }
    }
    return true;
}

struct ParsedStatusRequest {
    std::string method;
    std::string target;
    bool has_upgrade = false;
    bool has_browser_origin_header = false;
    bool has_transfer_encoding = false;
    bool has_expect = false;
    bool invalid_content_length = false;
    std::size_t content_length_count = 0;
    std::uint64_t content_length = 0;
    std::size_t session_header_count = 0;
    std::string session_id;
    std::optional<std::string> quality;
    std::optional<std::string> fps;
};

[[nodiscard]] std::optional<ParsedStatusRequest> parse_status_http_request(std::string_view raw) {
    const std::size_t line_end = raw.find("\r\n");
    if (line_end == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view req_line = raw.substr(0, line_end);
    const std::size_t sp1 = req_line.find(' ');
    if (sp1 == std::string_view::npos || sp1 == 0U) {
        return std::nullopt;
    }
    const std::size_t sp2 = req_line.find(' ', sp1 + 1U);
    if (sp2 == std::string_view::npos || sp2 == sp1 + 1U) {
        return std::nullopt;
    }
    if (req_line.find(' ', sp2 + 1U) != std::string_view::npos) {
        return std::nullopt;
    }

    const std::string_view version = req_line.substr(sp2 + 1U);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") {
        return std::nullopt;
    }

    ParsedStatusRequest parsed;
    parsed.method.assign(req_line.substr(0, sp1));
    parsed.target.assign(req_line.substr(sp1 + 1U, sp2 - sp1 - 1U));

    const std::string session_header_lower = to_lower_ascii(status::kCompanionSessionHeader);

    std::size_t pos = line_end + 2U;
    while (pos < raw.size()) {
        const std::size_t next = raw.find("\r\n", pos);
        if (next == std::string_view::npos || next == pos) {
            break;
        }
        const std::string_view line = raw.substr(pos, next - pos);
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0U) {
            return std::nullopt;
        }
        const std::string name = to_lower_ascii(trim_ows(line.substr(0, colon)));
        const std::string_view val = trim_ows(line.substr(colon + 1U));
        if ((name == "upgrade" || name == "sec-websocket-key") && !val.empty()) {
            parsed.has_upgrade = true;
        } else if (
            name == "origin" ||
            name == "referer" ||
            name.rfind("sec-fetch-", 0U) == 0U) {
            parsed.has_browser_origin_header = true;
        } else if (name == "transfer-encoding") {
            parsed.has_transfer_encoding = true;
        } else if (name == "expect") {
            parsed.has_expect = true;
        } else if (name == "content-length") {
            ++parsed.content_length_count;
            std::uint64_t len = 0;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), len);
            if (val.empty() || ec != std::errc{} || ptr != val.data() + val.size()) {
                parsed.invalid_content_length = true;
            } else {
                parsed.content_length = len;
            }
        } else if (name == "x-xiascreen-quality" || name == "x-xiascreen-fps") {
            auto& field = name == "x-xiascreen-quality" ? parsed.quality : parsed.fps;
            if (field) return std::nullopt;
            field.emplace(val);
        } else if (name == session_header_lower) {
            ++parsed.session_header_count;
            parsed.session_id.assign(val);
        }
        pos = next + 2U;
    }

    return parsed;
}

[[nodiscard]] std::string build_status_http_response(
    std::string_view status_line,
    std::string_view content_type,
    std::string_view body,
    std::string_view extra_headers = {}) {
    std::string resp;
    resp.reserve(body.size() + extra_headers.size() + 256U);
    resp.append("HTTP/1.1 ");
    resp.append(status_line);
    resp.append("\r\nContent-Type: ");
    resp.append(content_type);
    resp.append("\r\nContent-Length: ");
    resp.append(std::to_string(body.size()));
    resp.append("\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n");
    if (!extra_headers.empty()) {
        resp.append(extra_headers);
    }
    resp.append("Connection: close\r\n\r\n");
    resp.append(body);
    return resp;
}

} // namespace

class StatusHttpConnection : public std::enable_shared_from_this<StatusHttpConnection> {
public:
    StatusHttpConnection(asio::ip::tcp::socket socket, std::shared_ptr<StatusHttpServer> server)
        : socket_(std::move(socket)),
          strand_(asio::make_strand(socket_.get_executor())),
          timeout_timer_(socket_.get_executor()),
          server_(std::move(server)) {}

    void start() {
        auto self = shared_from_this();
        asio::post(strand_, [this, self]() {
            if (closed_) {
                return;
            }
            std::error_code ec;
            socket_.set_option(asio::ip::tcp::no_delay(true), ec);

            timeout_timer_.expires_after(server_->request_timeout());
            timeout_timer_.async_wait(
                asio::bind_executor(strand_, [this, self](std::error_code timer_ec) {
                    if (!timer_ec && !closed_) {
                        close_on_strand();
                    }
                }));

            read_request_headers();
        });
    }

    void close() {
        auto self = shared_from_this();
        asio::post(strand_, [this, self]() { close_on_strand(); });
    }

private:
    void read_request_headers() {
        if (closed_) {
            return;
        }
        auto self = shared_from_this();
        socket_.async_read_some(
            asio::buffer(read_chunk_.data(), read_chunk_.size()),
            asio::bind_executor(strand_, [this, self](std::error_code ec, std::size_t bytes_read) {
                if (closed_ || ec) {
                    close_on_strand();
                    return;
                }
                http_buf_.append(read_chunk_.data(), bytes_read);
                const std::size_t header_end = http_buf_.find("\r\n\r\n");
                if (header_end == std::string::npos) {
                    if (http_buf_.size() > kMaxStatusHttpHeaderBytes) {
                        send_and_close(build_status_http_response(
                            "431 Request Header Fields Too Large",
                            "text/plain; charset=utf-8",
                            "Headers too large"));
                        return;
                    }
                    read_request_headers();
                    return;
                }

                if (header_end > kMaxStatusHttpHeaderBytes) {
                    send_and_close(build_status_http_response(
                        "431 Request Header Fields Too Large",
                        "text/plain; charset=utf-8",
                        "Headers too large"));
                    return;
                }

                const auto parsed = parse_status_http_request(
                    std::string_view(http_buf_.data(), header_end + 4U));
                if (!parsed.has_value()) {
                    send_and_close(build_status_http_response(
                        "400 Bad Request",
                        "text/plain; charset=utf-8",
                        "Malformed HTTP request"));
                    return;
                }

                if (parsed->target == status::kCompanionStatusPath) {
                    if (parsed->method != "GET") {
                        send_and_close(build_status_http_response(
                            "405 Method Not Allowed",
                            "text/plain; charset=utf-8",
                            "Method Not Allowed",
                            "Allow: GET\r\n"));
                        return;
                    }

                    if (parsed->has_upgrade) {
                        send_and_close(build_status_http_response(
                            "400 Bad Request",
                            "text/plain; charset=utf-8",
                            "Protocol upgrades are not supported"));
                        return;
                    }

                    send_and_close(build_status_http_response(
                        "200 OK",
                        "application/json; charset=utf-8",
                        server_->status_json()));
                    return;
                }

                const bool quality = parsed->target == "/quality" && server_->on_quality_;
                if (quality || (parsed->target == status::kCompanionDisconnectPath && server_->has_disconnect_handler())) {
                    if (parsed->method != "POST") {
                        send_and_close(build_status_http_response(
                            "405 Method Not Allowed",
                            "text/plain; charset=utf-8",
                            "Method Not Allowed",
                            "Allow: POST\r\n"));
                        return;
                    }

                    if (parsed->has_upgrade) {
                        send_and_close(build_status_http_response(
                            "400 Bad Request",
                            "text/plain; charset=utf-8",
                            "Protocol upgrades are not supported"));
                        return;
                    }

                    if (parsed->has_browser_origin_header) {
                        send_and_close(build_status_http_response(
                            "403 Forbidden",
                            "application/json; charset=utf-8",
                            R"({"ok":false,"error":"forbidden_origin"})"));
                        return;
                    }

                    const bool has_body_bytes = http_buf_.size() > header_end + 4U;
                    if (parsed->has_transfer_encoding ||
                        parsed->has_expect ||
                        parsed->invalid_content_length ||
                        parsed->content_length_count > 1U ||
                        parsed->content_length > 0U ||
                        has_body_bytes) {
                        send_and_close(build_status_http_response(
                            "400 Bad Request",
                            "application/json; charset=utf-8",
                            R"({"ok":false,"error":"empty_body_required"})"));
                        return;
                    }

                    if (parsed->session_header_count != 1U ||
                        !is_valid_session_token(parsed->session_id)) {
                        send_and_close(build_status_http_response(
                            "400 Bad Request",
                            "application/json; charset=utf-8",
                            R"({"ok":false,"error":"invalid_session_header"})"));
                        return;
                    }

                    if (quality) {
                        const auto choice = session::parse_stream_choice(
                            parsed->quality.value_or(""), parsed->fps.value_or(""));
                        if (!choice) {
                            send_and_close(build_status_http_response(
                                "400 Bad Request", "application/json", R"({"error":"invalid_choice"})"));
                            return;
                        }
                        auto change = server_->on_quality_(parsed->session_id, *choice);
                        using Outcome = StatusHttpServer::QualityOutcome;
                        if (change.outcome == Outcome::Conflict) {
                            send_and_close(build_status_http_response(
                                "409 Conflict", "application/json", R"({"error":"session_changed_or_busy"})"));
                        } else if (change.outcome == Outcome::Unsupported) {
                            send_and_close(build_status_http_response(
                                "422 Unprocessable Content", "application/json", R"({"error":"unsupported"})"));
                        } else {
                            send_and_close(build_status_http_response(
                                "202 Accepted", "application/json", R"({"ok":true,"accepted":true})"),
                                std::move(change.after_response));
                        }
                        return;
                    }
                    auto result = server_->handle_disconnect(parsed->session_id);
                    switch (result.outcome) {
                        case StatusHttpServer::DisconnectOutcome::Disconnected:
                            send_and_close(
                                build_status_http_response(
                                    "200 OK",
                                    "application/json; charset=utf-8",
                                    R"({"ok":true,"disconnected":true,"state":"idle"})"),
                                [after = std::move(result.after_response)](bool) { if (after) after(); });
                            return;
                        case StatusHttpServer::DisconnectOutcome::NoActiveSession:
                        case StatusHttpServer::DisconnectOutcome::SessionMismatch:
                            send_and_close(build_status_http_response(
                                "409 Conflict",
                                "application/json; charset=utf-8",
                                R"({"ok":false,"error":"session_not_active"})"));
                            return;
                        case StatusHttpServer::DisconnectOutcome::NotSupported:
                            send_and_close(build_status_http_response(
                                "404 Not Found",
                                "text/plain; charset=utf-8",
                                "Not Found"));
                            return;
                    }
                }

                send_and_close(build_status_http_response(
                    "404 Not Found",
                    "text/plain; charset=utf-8",
                    "Not Found"));
            }));
    }

    void send_and_close(std::string response, std::function<void(bool)> after_write = {}) {
        if (closed_) {
            return;
        }
        auto self = shared_from_this();
        auto payload = std::make_shared<std::string>(std::move(response));
        asio::async_write(
            socket_,
            asio::buffer(payload->data(), payload->size()),
            asio::bind_executor(
                strand_,
                [this, self, payload, after = std::move(after_write)](std::error_code ec, std::size_t) mutable {
                    close_on_strand();
                    if (after) {
                        after(!ec);
                    }
                }));
    }

    void close_on_strand() {
        if (closed_) {
            return;
        }
        closed_ = true;
        timeout_timer_.cancel();
        std::error_code ec;
        socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        socket_.close(ec);
        server_->unregister_connection(this);
    }

    asio::ip::tcp::socket socket_;
    asio::strand<asio::any_io_executor> strand_;
    asio::steady_timer timeout_timer_;
    std::shared_ptr<StatusHttpServer> server_;
    std::array<char, 2048> read_chunk_{};
    std::string http_buf_;
    bool closed_ = false;
};

StatusHttpServer::StatusHttpServer(
    asio::io_context& io,
    StatusJsonProvider build_status_json,
    std::uint16_t port,
    std::chrono::milliseconds request_timeout,
    DisconnectHandler on_disconnect,
    QualityHandler on_quality)
    : build_status_json_(std::move(build_status_json)),
      on_disconnect_(std::move(on_disconnect)),
      on_quality_(std::move(on_quality)),
      requested_port_(port),
      request_timeout_(request_timeout),
      acceptor_(io) {}

bool StatusHttpServer::start(std::string& error_out) {
    std::error_code ec;
    const asio::ip::tcp::endpoint ep(asio::ip::address_v4::loopback(), requested_port_);

    acceptor_.open(ep.protocol(), ec);
    if (ec) {
        error_out = "Failed to open status listener socket: " + ec.message();
        return false;
    }

#if defined(_WIN32) && defined(SO_EXCLUSIVEADDRUSE)
    const int exclusive = 1;
    ::setsockopt(
        acceptor_.native_handle(),
        SOL_SOCKET,
        SO_EXCLUSIVEADDRUSE,
        reinterpret_cast<const char*>(&exclusive),
        static_cast<int>(sizeof(exclusive)));
#endif

    acceptor_.bind(ep, ec);
    if (ec) {
        error_out = "Failed to bind loopback status listener on 127.0.0.1:" +
                    std::to_string(requested_port_) + ": " + ec.message();
        std::error_code close_ec;
        acceptor_.close(close_ec);
        return false;
    }

    acceptor_.listen(16, ec);
    if (ec) {
        error_out = "Failed to listen on loopback status socket: " + ec.message();
        std::error_code close_ec;
        acceptor_.close(close_ec);
        return false;
    }

    bound_port_ = acceptor_.local_endpoint(ec).port();
    if (ec || bound_port_ == 0U) {
        error_out = "Failed to query bound loopback status port: " + ec.message();
        std::error_code close_ec;
        acceptor_.close(close_ec);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = false;
    }
    do_accept();
    return true;
}

void StatusHttpServer::stop() {
    std::vector<std::shared_ptr<StatusHttpConnection>> active;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) {
            return;
        }
        stopped_ = true;
        active.reserve(connections_.size());
        for (const auto& weak : connections_) {
            if (auto sp = weak.lock()) {
                active.push_back(std::move(sp));
            }
        }
        connections_.clear();
    }

    std::error_code ec;
    acceptor_.close(ec);

    for (auto& conn : active) {
        conn->close();
    }
}

std::size_t StatusHttpServer::active_connection_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t count = 0;
    for (const auto& weak : connections_) {
        if (!weak.expired()) {
            ++count;
        }
    }
    return count;
}

bool StatusHttpServer::try_register_connection(const std::shared_ptr<StatusHttpConnection>& conn) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopped_) {
        return false;
    }
    connections_.erase(
        std::remove_if(
            connections_.begin(),
            connections_.end(),
            [](const std::weak_ptr<StatusHttpConnection>& weak) { return weak.expired(); }),
        connections_.end());
    if (connections_.size() >= kMaxConcurrentStatusConnections) {
        return false;
    }
    connections_.push_back(conn);
    return true;
}

void StatusHttpServer::unregister_connection(const StatusHttpConnection* conn) {
    std::lock_guard<std::mutex> lock(mutex_);
    connections_.erase(
        std::remove_if(
            connections_.begin(),
            connections_.end(),
            [conn](const std::weak_ptr<StatusHttpConnection>& weak) {
                auto sp = weak.lock();
                return !sp || sp.get() == conn;
            }),
        connections_.end());
}

std::string StatusHttpServer::status_json() const {
    if (build_status_json_) {
        return build_status_json_();
    }
    return status::serialize_companion_status_json(status::CompanionStatusSnapshot{});
}

StatusHttpServer::DisconnectResult StatusHttpServer::handle_disconnect(std::string_view session_id) const {
    if (on_disconnect_) {
        return on_disconnect_(session_id);
    }
    return DisconnectResult{};
}

void StatusHttpServer::do_accept() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) {
            return;
        }
    }

    auto self = shared_from_this();
    acceptor_.async_accept([this, self](std::error_code ec, asio::ip::tcp::socket peer) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopped_) {
                return;
            }
        }
        if (!ec) {
            auto conn = std::make_shared<StatusHttpConnection>(std::move(peer), self);
            if (try_register_connection(conn)) {
                conn->start();
            } else {
                conn->close();
            }
        }
        do_accept();
    });
}

} // namespace works::dreamteam::xiascreen::net
