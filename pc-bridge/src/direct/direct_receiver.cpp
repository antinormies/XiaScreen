#include "direct/direct_receiver.hpp"
#include "platform/platform.hpp"
#include "status/companion_status.hpp"
#include "xiascreen/protocol/ws_wire.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <iostream>
#include <sstream>

namespace works::dreamteam::xiascreen::direct {

namespace {

constexpr std::size_t kMaxPendingWrites = 128U;
constexpr auto kDisconnectDrainTimeout = std::chrono::milliseconds{500};

[[nodiscard]] std::optional<std::string> json_str(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t kpos = json.find(needle);
    if (kpos == std::string_view::npos) return std::nullopt;
    const std::size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    const std::size_t q1 = json.find('"', colon + 1U);
    if (q1 == std::string_view::npos) return std::nullopt;
    std::string out;
    for (std::size_t i = q1 + 1U; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1U < json.size()) {
            const char esc = json[++i];
            switch (esc) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(esc); break;
            }
        } else if (json[i] == '"') {
            return out;
        } else {
            out.push_back(json[i]);
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<bool> json_bool(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t kpos = json.find(needle);
    if (kpos == std::string_view::npos) return std::nullopt;
    const std::size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    std::size_t pos = colon + 1U;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (json.substr(pos, 4U) == "true") return true;
    if (json.substr(pos, 5U) == "false") return false;
    return std::nullopt;
}

[[nodiscard]] std::optional<std::uint64_t> json_u64(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t kpos = json.find(needle);
    if (kpos == std::string_view::npos) return std::nullopt;
    const std::size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    std::size_t pos = colon + 1U;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size() || json[pos] < '0' || json[pos] > '9') return std::nullopt;
    std::uint64_t val = 0;
    while (pos < json.size() && json[pos] >= '0' && json[pos] <= '9') {
        val = val * 10ULL + static_cast<std::uint64_t>(json[pos] - '0');
        ++pos;
    }
    return val;
}

[[nodiscard]] bool is_local_peer_address(const asio::ip::address& addr) noexcept {
    if (addr.is_loopback()) return true;
    if (addr.is_v4()) {
        return is_local_or_private_ipv4_string(addr.to_string());
    }
    if (addr.is_v6()) {
        const auto v6 = addr.to_v6();
        if (v6.is_v4_mapped()) {
            const auto v4 = asio::ip::make_address_v4(asio::ip::v4_mapped, v6);
            return is_local_or_private_ipv4_string(v4.to_string());
        }
        const auto bytes = v6.to_bytes();
        // Link-local fe80::/10 or ULA fc00::/7
        return (bytes[0] == 0xFEU && (bytes[1] & 0xC0U) == 0x80U) ||
               ((bytes[0] & 0xFEU) == 0xFCU);
    }
    return false;
}

[[nodiscard]] bool is_valid_transport_for_channel(
    ChannelKind kind,
    std::string_view transport_mode,
    std::string_view local_ip) noexcept {
    if (kind == ChannelKind::UsbAoa) {
        return transport_mode == "usb_aoa";
    }
    if (transport_mode == "wifi") {
        return true;
    }
    if (transport_mode == "usb_net") {
        // Never grant USB status solely on client claim over Wi-Fi/Ethernet; require a proven USB interface.
        return is_verified_usb_local_ipv4(local_ip);
    }
    return false;
}

[[nodiscard]] std::string normalized_transport(std::string_view transport_mode) {
    if (transport_mode == "usb_aoa" || transport_mode == "usb_net") {
        return "usb";
    }
    if (transport_mode == "wifi") {
        return "wifi";
    }
    return {};
}

[[nodiscard]] std::string sanitize_label(std::string_view raw, std::size_t max_len = 64U) {
    std::string out;
    out.reserve(std::min(raw.size(), max_len));
    for (const char ch : raw) {
        if (out.size() >= max_len) break;
        const auto uc = static_cast<unsigned char>(ch);
        if (uc >= 0x20U && uc != 0x7FU) {
            out.push_back(ch);
        }
    }
    return out.empty() ? std::string("Android Phone") : out;
}

// Shared control-message processor for both TCP and USB AOA direct peers.
void process_direct_control(
    std::uint64_t conn_id,
    ChannelKind kind,
    bool remote_is_local,
    std::string_view local_ip,
    const std::shared_ptr<DirectReceiver>& receiver,
    bool& authenticated,
    const std::function<void(std::chrono::seconds)>& extend_timeout,
    const std::function<void()>& on_authenticated,
    std::string_view json,
    const std::function<void(std::string_view)>& send_control,
    const std::function<void()>& close_peer,
    const std::function<void()>& close_active_peer) {
    if (!receiver->accepts_peer(conn_id)) {
        close_peer();
        return;
    }
    const auto type = json_str(json, "type");
    if (!type.has_value()) {
        close_peer();
        return;
    }

    if (!authenticated) {
        if (*type == "pair_request") {
            if (!remote_is_local) {
                send_control(R"({"type":"pair_result","approved":false,"error":"Pairing is restricted to local networks or USB"})");
                close_peer();
                return;
            }
            const auto device_id = json_str(json, "deviceId");
            const auto device_name = sanitize_label(json_str(json, "deviceName").value_or("Android Phone"));
            const auto invite_token = json_str(json, "inviteToken");
            const auto client_nonce = json_str(json, "clientNonce");
            const bool remember = json_bool(json, "remember").value_or(false);

            if (!device_id || device_id->empty() || device_id->size() > 64U ||
                !invite_token || invite_token->empty() ||
                !client_nonce || client_nonce->size() < 8U) {
                send_control(R"({"type":"pair_result","approved":false,"error":"Malformed pairing request"})");
                close_peer();
                return;
            }

            auto store = receiver->pairing_store();
            if (!store->consume_invitation_token(*invite_token)) {
                send_control(R"({"type":"pair_result","approved":false,"error":"Invitation expired, already used, or invalid"})");
                close_peer();
                return;
            }

            if (extend_timeout) {
                extend_timeout(kPendingApprovalTimeout + std::chrono::seconds{5});
            }

            const std::string verify_code = compute_verify_code(
                store->cert_sha256_hex(),
                *device_id,
                *client_nonce,
                *invite_token);

            std::ostringstream ch;
            ch << R"({"type":"pair_challenge","pcId":")" << status::escape_json_string(store->pc_id())
               << R"(","pcName":")" << status::escape_json_string(store->pc_name())
               << R"(","verifyCode":")" << verify_code
               << R"(","pendingApproval":true})";
            send_control(ch.str());

            const std::string req_id = store->submit_pending_pairing(
                *device_id,
                device_name,
                verify_code,
                remember,
                [store, send_control, close_peer](ApprovalDecision decision, std::string device_token) {
                    if (decision == ApprovalDecision::Approved && !device_token.empty()) {
                        std::ostringstream ok;
                        ok << R"({"type":"pair_result","approved":true,"pcId":")"
                           << status::escape_json_string(store->pc_id())
                           << R"(","pcName":")" << status::escape_json_string(store->pc_name())
                           << R"(","deviceToken":")" << status::escape_json_string(device_token)
                           << R"("})";
                        send_control(ok.str());
                    } else {
                        const std::string_view err =
                            (decision == ApprovalDecision::Expired) ? "Pairing approval timed out on PC"
                                                                    : "Pairing rejected on PC";
                        send_control(
                            std::string(R"({"type":"pair_result","approved":false,"error":")") +
                            std::string(err) + R"("})");
                        close_peer();
                    }
                });

            if (!req_id.empty()) {
                receiver->notify_pairing_requested(PendingPairingInfo{
                    .request_id = req_id,
                    .device_id = *device_id,
                    .device_name = device_name,
                    .verify_code = verify_code,
                    .remember = remember,
                    .remaining_seconds = kPendingApprovalTimeout.count(),
                });
            }
            return;
        }

        if (*type == "probe_request") {
            const auto device_id = json_str(json, "deviceId");
            const auto device_token = json_str(json, "deviceToken");
            const auto transport_mode = json_str(json, "transport").value_or("wifi");
            if (!device_id || !device_token ||
                !is_valid_transport_for_channel(kind, transport_mode, local_ip) ||
                !receiver->pairing_store()->authenticate_device(*device_id, *device_token).has_value()) {
                send_control(R"({"type":"probe_result","ok":false,"error":"Not paired or route mismatch"})");
                close_peer();
                return;
            }
            std::ostringstream ok;
            ok << R"({"type":"probe_result","ok":true,"pcName":")"
               << status::escape_json_string(receiver->pairing_store()->pc_name())
               << R"(","busy":)" << (receiver->has_active_session() ? "true" : "false") << "}";
            send_control(ok.str());
            return;
        }

        if (*type == "auth_request") {
            const auto device_id = json_str(json, "deviceId");
            const auto device_token = json_str(json, "deviceToken");
            const auto transport_mode = json_str(json, "transport").value_or("wifi");

            if (!device_id || !device_token || !is_valid_transport_for_channel(kind, transport_mode, local_ip)) {
                send_control(R"({"type":"auth_result","ok":false,"error":"Invalid credentials or route mismatch"})");
                close_peer();
                return;
            }

            const auto device = receiver->pairing_store()->authenticate_device(*device_id, *device_token);
            if (!device.has_value()) {
                send_control(R"({"type":"auth_result","ok":false,"error":"Device is not paired or was forgotten"})");
                close_peer();
                return;
            }

            std::string session_id;
            std::string act_err;
            if (!receiver->try_activate_session(
                    conn_id,
                    *device,
                    transport_mode,
                    session_id,
                    send_control,
                    close_active_peer,
                    act_err)) {
                send_control(
                    R"({"type":"auth_result","ok":false,"error":")" +
                    status::escape_json_string(act_err) + R"("})");
                close_peer();
                return;
            }

            authenticated = true;
            if (on_authenticated) {
                on_authenticated();
            }
            std::ostringstream ok;
            ok << R"({"type":"auth_result","ok":true,"sessionId":")" << status::escape_json_string(session_id)
               << R"(","pcName":")" << status::escape_json_string(receiver->pairing_store()->pc_name())
               << R"(","preferredVideoCodec":")" << status::escape_json_string(receiver->preferred_video_codec())
               << R"(","maxSize":)" << receiver->max_size_ceiling()
               << R"(,"maxFps":)" << receiver->max_fps_ceiling()
               << "}";
            send_control(ok.str());
            return;
        }

        // Any other message prior to auth is rejected.
        send_control(R"({"type":"error","error":"Authentication required"})");
        close_peer();
        return;
    }

    // Authenticated control messages:
    if (*type == "ping") {
        const auto ts = json_u64(json, "tsUs").value_or(0ULL);
        send_control(R"({"type":"pong","tsUs":)" + std::to_string(ts) + "}");
        return;
    }

    if (*type == "session_info") {
        if (const auto name = json_str(json, "deviceName"); name.has_value()) {
            receiver->on_session_info(conn_id, sanitize_label(*name));
        }
        return;
    }

    if (*type == "stop_session") {
        receiver->on_explicit_stop_session(conn_id);
        close_peer();
        return;
    }
}

} // namespace

// Async TLS 1.3 TCP peer handling Wi-Fi and opt-in verified USB network senders.
class DirectTcpPeer : public std::enable_shared_from_this<DirectTcpPeer> {
public:
    DirectTcpPeer(
        std::uint64_t conn_id,
        asio::ip::tcp::socket socket,
        std::shared_ptr<DirectReceiver> receiver,
        std::unique_ptr<TlsSessionEngine> tls)
        : conn_id_(conn_id),
          socket_(std::move(socket)),
          strand_(asio::make_strand(socket_.get_executor())),
          unauth_timer_(socket_.get_executor()),
          drain_timer_(socket_.get_executor()),
          receiver_(std::move(receiver)),
          tls_(std::move(tls)) {
        std::error_code ep_ec;
        const auto remote_ep = socket_.remote_endpoint(ep_ec);
        remote_is_local_ = !ep_ec && is_local_peer_address(remote_ep.address());
        const auto local_ep = socket_.local_endpoint(ep_ec);
        if (!ep_ec) {
            local_ip_ = local_ep.address().to_string();
        }
        decoder_ = std::make_unique<protocol::DirectFrameDecoder>(protocol::DirectFrameCallbacks{
            .on_control_json =
                [this](std::string_view json) {
                    auto weak_self = weak_from_this();
                    process_direct_control(
                        conn_id_,
                        ChannelKind::TcpLan,
                        remote_is_local_,
                        local_ip_,
                        receiver_,
                        authenticated_,
                        [this](std::chrono::seconds timeout) { arm_unauth_timer(timeout); },
                        [this]() { mark_authenticated(); },
                        json,
                        [weak_self](std::string_view reply) {
                            if (auto self = weak_self.lock()) {
                                self->send_control_json(reply);
                            }
                        },
                        [weak_self]() {
                            if (auto self = weak_self.lock()) {
                                self->close();
                            }
                        },
                        [weak_self]() {
                            if (auto self = weak_self.lock()) {
                                self->close_gracefully();
                            }
                        });
                },
            .on_video_config =
                [this](const protocol::DirectVideoConfig& cfg) {
                    if (!authenticated_) {
                        close();
                        return;
                    }
                    receiver_->on_video_config(conn_id_, cfg);
                },
            .on_video_packet =
                [this](std::uint64_t pts_us, bool is_keyframe, std::span<const std::byte> payload) {
                    if (!authenticated_) {
                        close();
                        return;
                    }
                    receiver_->on_video_packet(conn_id_, pts_us, is_keyframe, payload);
                },
            .on_audio_config =
                [this](const protocol::DirectAudioConfig& cfg) {
                    if (!authenticated_) {
                        close();
                        return;
                    }
                    receiver_->on_audio_config(conn_id_, cfg);
                },
            .on_audio_packet =
                [this](std::uint64_t pts_us, std::span<const std::byte> payload) {
                    if (!authenticated_) {
                        close();
                        return;
                    }
                    receiver_->on_audio_packet(conn_id_, pts_us, payload);
                },
            .on_error =
                [this](std::string_view) {
                    close();
                },
        });
    }

    void start() {
        std::error_code ec;
        socket_.set_option(asio::ip::tcp::no_delay(true), ec);
        arm_unauth_timer(kUnauthPeerTimeout);
        do_read();
    }

    void send_control_json(std::string_view json) {
        auto self = shared_from_this();
        auto frame = protocol::encode_direct_control_json(json);
        asio::post(strand_, [this, self, frame = std::move(frame)]() {
            if (closed_ || graceful_close_ || !tls_->handshake_complete()) {
                return;
            }
            const auto res = tls_->encrypt_plaintext(frame);
            if (res.failed) {
                close_on_strand("TLS encrypt error");
                return;
            }
            enqueue_cipher(res.encrypted_to_send);
        });
    }

    void close() {
        auto self = shared_from_this();
        asio::post(strand_, [this, self]() {
            // Listener shutdown also closes every peer. Keep an explicit disconnect
            // in flight until its write completes or the drain timer fires.
            if (!graceful_close_) close_on_strand("closed");
        });
    }

    // Explicit PC disconnect: flush already-queued writes (including the final disconnect
    // control frame) with a short bounded timeout before closing the socket.
    void close_gracefully() {
        auto self = shared_from_this();
        asio::post(strand_, [this, self]() { begin_graceful_close_on_strand(); });
    }

private:
    void do_read() {
        auto self = shared_from_this();
        socket_.async_read_some(
            asio::buffer(read_buf_.data(), read_buf_.size()),
            asio::bind_executor(strand_, [this, self](std::error_code ec, std::size_t n) {
                if (closed_ || graceful_close_) {
                    return;
                }
                if (ec) {
                    close_on_strand("peer disconnected");
                    return;
                }
                if (!authenticated_) {
                    pre_auth_bytes_ += n;
                    if (pre_auth_bytes_ > kMaxPreAuthEncryptedBytes) {
                        close_on_strand("pre-auth byte budget exceeded");
                        return;
                    }
                }
                const auto res = tls_->feed_encrypted(std::span<const std::byte>{read_buf_.data(), n});
                if (!res.encrypted_to_send.empty()) {
                    enqueue_cipher(res.encrypted_to_send);
                }
                if (res.failed) {
                    close_on_strand(res.error);
                    return;
                }
                if (!res.decrypted_plaintext.empty()) {
                    if (!decoder_->feed(res.decrypted_plaintext)) {
                        close_on_strand("direct frame error");
                        return;
                    }
                }
                if (res.peer_closed) {
                    close_on_strand("TLS peer closed");
                    return;
                }
                if (!closed_) {
                    do_read();
                }
            }));
    }

    void enqueue_cipher(const std::vector<std::byte>& bytes) {
        if (closed_ || bytes.empty()) {
            return;
        }
        if (write_queue_.size() >= kMaxPendingWrites) {
            close_on_strand("write queue overflow");
            return;
        }
        write_queue_.push_back(std::make_shared<std::vector<std::byte>>(bytes));
        if (!writing_) {
            do_write();
        }
    }

    void do_write() {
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
                    close_on_strand("write error");
                    return;
                }
                if (!write_queue_.empty()) {
                    write_queue_.pop_front();
                }
                if (write_queue_.empty() && graceful_close_) {
                    close_on_strand("closed");
                    return;
                }
                do_write();
            }));
    }

    void begin_graceful_close_on_strand() {
        if (closed_ || graceful_close_) {
            return;
        }
        graceful_close_ = true;
        // Stop accepting new inbound work and release the active session immediately,
        // without waiting for the final disconnect control to drain.
        std::error_code ec;
        socket_.shutdown(asio::ip::tcp::socket::shutdown_receive, ec);
        receiver_->on_peer_closed(conn_id_, "closed");
        if (closed_) {
            return;
        }
        if (write_queue_.empty()) {
            close_on_strand("closed");
            return;
        }
        auto self = shared_from_this();
        drain_timer_.expires_after(kDisconnectDrainTimeout);
        drain_timer_.async_wait(asio::bind_executor(strand_, [this, self](std::error_code timer_ec) {
            if (!timer_ec && !closed_ && graceful_close_) {
                close_on_strand("disconnect drain timeout");
            }
        }));
    }

    void arm_unauth_timer(std::chrono::seconds duration) {
        if (closed_ || authenticated_) {
            return;
        }
        auto self = shared_from_this();
        unauth_timer_.expires_after(duration);
        unauth_timer_.async_wait(asio::bind_executor(strand_, [this, self](std::error_code ec) {
            if (!ec && !closed_ && !authenticated_) {
                close_on_strand("unauthenticated peer timeout");
            }
        }));
    }

    void mark_authenticated() {
        if (counted_as_unauth_) {
            counted_as_unauth_ = false;
            receiver_->on_unauthenticated_peer_removed();
        }
        unauth_timer_.cancel();
    }

    void close_on_strand(std::string_view reason) {
        if (closed_) {
            return;
        }
        closed_ = true;
        unauth_timer_.cancel();
        drain_timer_.cancel();
        if (counted_as_unauth_) {
            counted_as_unauth_ = false;
            receiver_->on_unauthenticated_peer_removed();
        }
        std::error_code ec;
        socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        socket_.close(ec);
        receiver_->on_peer_closed(conn_id_, reason);
    }

    std::uint64_t conn_id_;
    asio::ip::tcp::socket socket_;
    asio::strand<asio::any_io_executor> strand_;
    asio::steady_timer unauth_timer_;
    asio::steady_timer drain_timer_;
    std::shared_ptr<DirectReceiver> receiver_;
    std::unique_ptr<TlsSessionEngine> tls_;
    std::unique_ptr<protocol::DirectFrameDecoder> decoder_;
    std::array<std::byte, 65536> read_buf_{};
    std::deque<std::shared_ptr<std::vector<std::byte>>> write_queue_;
    bool remote_is_local_ = false;
    std::string local_ip_;
    std::size_t pre_auth_bytes_ = 0;
    bool counted_as_unauth_ = true;
    bool writing_ = false;
    bool authenticated_ = false;
    bool graceful_close_ = false;
    bool closed_ = false;
};

DirectLinkPeer::DirectLinkPeer(
    std::uint64_t conn_id,
    ChannelKind kind,
    std::shared_ptr<DirectReceiver> receiver,
    std::shared_ptr<DirectByteLink> link,
    std::unique_ptr<TlsSessionEngine> tls)
    : conn_id_(conn_id),
      kind_(kind),
      receiver_(std::move(receiver)),
      link_(std::move(link)),
      tls_(std::move(tls)) {
    decoder_ = std::make_unique<protocol::DirectFrameDecoder>(protocol::DirectFrameCallbacks{
        .on_control_json = [this](std::string_view json) { handle_control_json(json); },
        .on_video_config =
            [this](const protocol::DirectVideoConfig& cfg) {
                if (!authenticated_) {
                    close();
                    return;
                }
                receiver_->on_video_config(conn_id_, cfg);
            },
        .on_video_packet =
            [this](std::uint64_t pts_us, bool is_keyframe, std::span<const std::byte> payload) {
                if (!authenticated_) {
                    close();
                    return;
                }
                receiver_->on_video_packet(conn_id_, pts_us, is_keyframe, payload);
            },
        .on_audio_config =
            [this](const protocol::DirectAudioConfig& cfg) {
                if (!authenticated_) {
                    close();
                    return;
                }
                receiver_->on_audio_config(conn_id_, cfg);
            },
        .on_audio_packet =
            [this](std::uint64_t pts_us, std::span<const std::byte> payload) {
                if (!authenticated_) {
                    close();
                    return;
                }
                receiver_->on_audio_packet(conn_id_, pts_us, payload);
            },
        .on_error = [this](std::string_view) { close(); },
    });
}

void DirectLinkPeer::handle_control_json(std::string_view json) {
    auto weak_self = weak_from_this();
    process_direct_control(
        conn_id_,
        kind_,
        true, // USB AOA physical cable is always local
        {},
        receiver_,
        authenticated_,
        {},
        {},
        json,
        [weak_self](std::string_view reply) {
            if (auto self = weak_self.lock()) {
                self->send_control_json(reply);
            }
        },
        [weak_self]() {
            if (auto self = weak_self.lock()) {
                self->close();
            }
        },
        [weak_self]() {
            if (auto self = weak_self.lock()) {
                self->close();
            }
        });
}

void DirectLinkPeer::feed_encrypted_bytes(std::span<const std::byte> data) {
    std::vector<std::byte> plaintext;
    bool should_close = false;
    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (closed_) {
            return;
        }
        const auto res = tls_->feed_encrypted(data);
        if (!res.encrypted_to_send.empty() && link_) {
            if (!link_->write_bytes(res.encrypted_to_send)) {
                should_close = true;
            }
        }
        if (res.failed || res.peer_closed) {
            should_close = true;
        }
        plaintext = res.decrypted_plaintext;
    }

    if (!plaintext.empty() && !should_close) {
        if (!decoder_->feed(plaintext)) {
            should_close = true;
        }
    }
    if (should_close) {
        close();
    }
}

void DirectLinkPeer::send_frame_bytes(std::span<const std::byte> frame) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (closed_ || !tls_->handshake_complete() || !link_) {
        return;
    }
    const auto res = tls_->encrypt_plaintext(frame);
    if (res.failed || (!res.encrypted_to_send.empty() && !link_->write_bytes(res.encrypted_to_send))) {
        closed_ = true;
        link_->close();
        receiver_->on_peer_closed(conn_id_, "USB link write error");
    }
}

void DirectLinkPeer::send_control_json(std::string_view json) {
    const auto frame = protocol::encode_direct_control_json(json);
    send_frame_bytes(frame);
}

void DirectLinkPeer::close() {
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!closed_) {
            closed_ = true;
            notify = true;
            if (link_) {
                link_->close();
            }
        }
    }
    if (notify) {
        receiver_->on_peer_closed(conn_id_, "USB link closed");
    }
}

DirectReceiver::DirectReceiver(
    asio::io_context& io,
    std::string bind_host,
    std::uint16_t port,
    DirectIdentity identity,
    std::shared_ptr<PairingStore> pairing_store,
    session::StreamOptions stream_options,
    std::shared_ptr<net::HttpWsServer> ws_server,
    std::shared_ptr<native::NativeMediaSink> native_sink,
    DirectReceiverCallbacks callbacks)
    : io_(io),
      bind_host_(std::move(bind_host)),
      requested_port_(port),
      identity_(std::move(identity)),
      pairing_store_(std::move(pairing_store)),
      stream_options_(std::move(stream_options)),
      ws_server_(std::move(ws_server)),
      native_sink_(std::move(native_sink)),
      callbacks_(std::move(callbacks)),
      acceptor_(io),
      tick_timer_(io) {}

DirectReceiver::~DirectReceiver() {
    stop();
}

bool DirectReceiver::start(std::string& error_out) {
    error_out.clear();
    if (listening()) return true;
    std::error_code ec;
    const auto addr = asio::ip::make_address(bind_host_, ec);
    if (ec) {
        error_out = "Invalid direct bind address '" + bind_host_ + "': " + ec.message();
        return false;
    }

    const asio::ip::tcp::endpoint ep(addr, requested_port_);
    // A failed bind must leave the receiver retryable from the local controls.
    asio::ip::tcp::acceptor listener(io_);
    listener.open(ep.protocol(), ec);
    if (!ec) listener.set_option(asio::ip::tcp::acceptor::reuse_address(true), ec);
    if (!ec) listener.bind(ep, ec);
    if (!ec) listener.listen(16, ec);
    const auto port = ec ? 0 : listener.local_endpoint(ec).port();
    if (ec) {
        error_out = "Failed to listen on " + bind_host_ + ":" +
                    std::to_string(requested_port_) + ": " + ec.message();
        return false;
    }
    acceptor_ = std::move(listener);
    bound_port_ = static_cast<std::uint16_t>(port);
    stopped_ = false;
    do_accept();
    schedule_periodic_tick();
    return true;
}

void DirectReceiver::stop(StopReason reason) {
    if (stopped_) {
        return;
    }
    stopped_ = true;
    ++generation_;
    first_peer_id_ = next_conn_id_.load();
    bound_port_ = 0;
    std::error_code ec;
    tick_timer_.cancel();
    acceptor_.close(ec);

    std::vector<std::shared_ptr<DirectTcpPeer>> tcp_to_close;
    std::vector<std::shared_ptr<DirectLinkPeer>> link_to_close;
    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        for (const auto& wp : tcp_peers_) {
            if (auto p = wp.lock()) tcp_to_close.push_back(std::move(p));
        }
        tcp_peers_.clear();
        for (const auto& wp : link_peers_) {
            if (auto p = wp.lock()) link_to_close.push_back(std::move(p));
        }
        link_peers_.clear();
    }
    pairing_store_->cancel_listener_pairings(reason == StopReason::Reconnect);
    for (const auto& p : tcp_to_close) p->close();
    for (const auto& p : link_to_close) p->close();

    std::lock_guard<std::mutex> lock(state_mutex_);
    clear_active_session_locked("Disconnected. Select Connect to listen for a phone.");
}

void DirectReceiver::do_accept() {
    if (stopped_) {
        return;
    }
    auto self = shared_from_this();
    acceptor_.async_accept([this, self, generation = generation_](std::error_code ec, asio::ip::tcp::socket sock) {
        if (stopped_ || generation != generation_) {
            return;
        }
        if (!ec) {
            const std::size_t current_unauth = unauth_peer_count_.fetch_add(1U, std::memory_order_acq_rel);
            if (current_unauth >= kMaxUnauthenticatedPeers) {
                unauth_peer_count_.fetch_sub(1U, std::memory_order_acq_rel);
                std::error_code close_ec;
                sock.close(close_ec);
            } else {
                std::string tls_err;
                auto tls = TlsSessionEngine::create(
                    identity_.server_ssl_ctx(),
                    TlsSessionEngine::Role::Server,
                    {},
                    tls_err);
                if (tls) {
                    const std::uint64_t cid = next_conn_id_.fetch_add(1ULL, std::memory_order_relaxed);
                    auto peer = std::make_shared<DirectTcpPeer>(cid, std::move(sock), self, std::move(tls));
                    {
                        std::lock_guard<std::mutex> lock(peers_mutex_);
                        std::erase_if(tcp_peers_, [](const auto& wp) { return wp.expired(); });
                        tcp_peers_.push_back(peer);
                    }
                    peer->start();
                } else {
                    unauth_peer_count_.fetch_sub(1U, std::memory_order_acq_rel);
                }
            }
        }
        do_accept();
    });
}

void DirectReceiver::schedule_periodic_tick() {
    if (stopped_) {
        return;
    }
    tick_timer_.expires_after(std::chrono::milliseconds{500});
    auto self = shared_from_this();
    tick_timer_.async_wait([this, self, generation = generation_](std::error_code ec) {
        if (ec || stopped_ || generation != generation_) {
            return;
        }
        pairing_store_->expire_stale_pending();

        std::function<void(std::string_view)> send_ctrl;
        std::string ack_json;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (active_conn_id_ != 0U && active_send_control_) {
                send_ctrl = active_send_control_;
                const auto clients = ws_server_ ? ws_server_->client_count() : 0U;
                const auto reported_state =
                    (snapshot_.state == watchdog::SessionState::Streaming && snapshot_.metrics.video_frames == 0U)
                        ? watchdog::SessionState::Connecting
                        : snapshot_.state;
                std::ostringstream oss;
                oss << R"({"type":"stats_ack","sessionId":")" << status::escape_json_string(snapshot_.session_id)
                    << R"(","state":")" << watchdog::to_string(reported_state)
                    << R"(","width":)" << snapshot_.metrics.width
                    << R"(,"height":)" << snapshot_.metrics.height
                    << R"(,"videoFrames":)" << snapshot_.metrics.video_frames
                    << R"(,"videoBytes":)" << snapshot_.metrics.video_bytes
                    << R"(,"audioPackets":)" << snapshot_.metrics.audio_packets
                    << R"(,"audioBytes":)" << snapshot_.metrics.audio_bytes
                    << R"(,"clients":)" << clients << "}";
                ack_json = oss.str();
            }
        }
        if (send_ctrl && !ack_json.empty()) {
            send_ctrl(ack_json);
        }

        schedule_periodic_tick();
    });
}

std::shared_ptr<DirectLinkPeer> DirectReceiver::attach_byte_link(
    ChannelKind kind,
    std::shared_ptr<DirectByteLink> link,
    std::string& error_out) {
    if (stopped_) {
        error_out = "Phone listener disconnected";
        return nullptr;
    }
    auto tls = TlsSessionEngine::create(
        identity_.server_ssl_ctx(),
        TlsSessionEngine::Role::Server,
        {},
        error_out);
    if (!tls) {
        return nullptr;
    }
    const std::uint64_t cid = next_conn_id_.fetch_add(1ULL, std::memory_order_relaxed);
    auto peer = std::make_shared<DirectLinkPeer>(cid, kind, shared_from_this(), std::move(link), std::move(tls));
    {
        std::lock_guard<std::mutex> lock(peers_mutex_);
        std::erase_if(link_peers_, [](const auto& wp) { return wp.expired(); });
        link_peers_.push_back(peer);
    }
    return peer;
}

DirectStatusSnapshot DirectReceiver::status_snapshot() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return snapshot_;
}

void DirectReceiver::set_native_sink(std::shared_ptr<native::NativeMediaSink> sink) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    native_sink_ = std::move(sink);
}

void DirectReceiver::request_keyframe() {
    std::function<void(std::string_view)> send_ctrl;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        send_ctrl = active_send_control_;
    }
    if (send_ctrl) {
        send_ctrl(R"({"type":"request_keyframe"})");
    }
}

void DirectReceiver::disconnect_active(std::string_view reason) {
    std::function<void(std::string_view)> send_ctrl;
    std::function<void()> close_fn;
    std::string active_device_id;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        send_ctrl = active_send_control_;
        close_fn = active_close_;
        active_device_id = snapshot_.device_id;
    }
    // Explicit PC disconnect/Stop/Forget revokes session-only trust immediately (0s grace).
    if (!active_device_id.empty()) {
        pairing_store_->revoke_session_only_device(active_device_id);
    }
    if (send_ctrl) {
        send_ctrl(
            R"({"type":"disconnect","reason":")" + status::escape_json_string(reason) + R"("})");
    }
    if (close_fn) {
        close_fn();
    }
}

bool DirectReceiver::forget_device_and_disconnect(std::string_view device_id) {
    const bool removed = pairing_store_->forget_device(device_id);
    bool should_disconnect = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ != 0U && snapshot_.device_id == device_id) {
            should_disconnect = true;
        }
    }
    if (should_disconnect) {
        disconnect_active("Device forgotten on PC");
    }
    return removed;
}

void DirectReceiver::forget_all_and_disconnect() {
    pairing_store_->forget_all();
    disconnect_active("All paired devices forgotten on PC");
}

bool DirectReceiver::try_activate_session(
    std::uint64_t conn_id,
    const PairedDeviceInfo& device,
    std::string transport_mode,
    std::string& session_id_out,
    std::function<void(std::string_view)> send_control,
    std::function<void()> close_fn,
    std::string& error_out) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!accepts_peer(conn_id)) {
        error_out = "Phone listener disconnected";
        return false;
    }
    if (active_conn_id_ != 0U && active_conn_id_ != conn_id) {
        error_out = "Another paired phone is already sharing to this PC";
        return false;
    }
    active_conn_id_ = conn_id;
    active_send_control_ = std::move(send_control);
    active_close_ = std::move(close_fn);

    snapshot_ = DirectStatusSnapshot{};
    snapshot_.state = watchdog::SessionState::Connecting;
    snapshot_.session_id = status::generate_opaque_session_id();
    snapshot_.device_id = device.device_id;
    snapshot_.device_name = device.device_name;
    snapshot_.transport_mode = std::move(transport_mode);
    snapshot_.transport = normalized_transport(snapshot_.transport_mode);
    snapshot_.metrics.device_name = device.device_name;
    snapshot_.metrics.audio_codec = protocol::CodecId::Disabled;

    session_id_out = snapshot_.session_id;
    publish_status_locked("Paired phone connected — waiting for screen share video...");
    pairing_store_->mark_session_only_active(device.device_id);
    return true;
}

void DirectReceiver::on_explicit_stop_session(std::uint64_t conn_id) {
    std::string stopped_device_id;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ != conn_id) {
            return;
        }
        stopped_device_id = snapshot_.device_id;
    }
    // Explicit phone Stop revokes session-only trust immediately (0s grace).
    if (!stopped_device_id.empty()) {
        pairing_store_->revoke_session_only_device(stopped_device_id);
    }
}

void DirectReceiver::on_unauthenticated_peer_removed() noexcept {
    std::size_t expected = unauth_peer_count_.load(std::memory_order_acquire);
    while (expected > 0U &&
           !unauth_peer_count_.compare_exchange_weak(expected, expected - 1U, std::memory_order_acq_rel)) {
    }
}

bool DirectReceiver::has_active_session() const noexcept {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return active_conn_id_ != 0U;
}

void DirectReceiver::on_peer_closed(std::uint64_t conn_id, std::string_view reason) {
    std::string closed_device_id;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ != conn_id) {
            return;
        }
        closed_device_id = snapshot_.device_id;
        std::string msg = "Waiting for paired phone (";
        msg.append(reason);
        msg.push_back(')');
        clear_active_session_locked(msg);
    }
    // On unexpected link interruption (not already revoked by explicit Stop/Disconnect/Forget),
    // allow only a brief bounded reconnect grace window so a short hiccup can resume cleanly.
    if (!closed_device_id.empty()) {
        pairing_store_->begin_session_only_reconnect_grace(closed_device_id);
    }
}

void DirectReceiver::on_session_info(std::uint64_t conn_id, std::string_view device_name) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (active_conn_id_ != conn_id) return;
    snapshot_.device_name.assign(device_name);
    snapshot_.metrics.device_name.assign(device_name);
}

void DirectReceiver::on_video_config(
    std::uint64_t conn_id,
    const protocol::DirectVideoConfig& cfg) {
    std::shared_ptr<native::NativeMediaSink> native_sink;
    std::shared_ptr<net::HttpWsServer> ws;
    protocol::CodecId audio_codec = protocol::CodecId::Disabled;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ != conn_id) return;
        snapshot_.metrics.video_codec = cfg.codec;
        snapshot_.metrics.width = cfg.width;
        snapshot_.metrics.height = cfg.height;
        snapshot_.metrics.video_bytes += cfg.config_bytes.size();
        audio_codec = snapshot_.metrics.audio_codec.value_or(protocol::CodecId::Disabled);
        native_sink = native_sink_;
        ws = ws_server_;
    }

    if (native_sink) {
        native_sink->on_video_format(cfg.codec, cfg.width, cfg.height);
        if (!cfg.config_bytes.empty()) {
            protocol::MediaPacketHeader hdr{};
            hdr.pts_us = 0;
            hdr.payload_size = static_cast<std::uint32_t>(cfg.config_bytes.size());
            hdr.is_config = true;
            hdr.is_keyframe = false;
            native_sink->on_video_packet(hdr, cfg.config_bytes);
        }
    }

    if (ws) {
        const auto wall_us = platform::now_epoch_us();
        protocol::SessionMeta meta{.width = cfg.width, .height = cfg.height, .client_resized = false};
        ws->set_cached_geometry_frame(
            protocol::build_session_geometry_envelope(meta, cfg.codec, audio_codec, wall_us));
        if (!cfg.config_bytes.empty()) {
            ws->set_cached_video_config_frame(protocol::build_media_envelope(
                protocol::WsMediaType::Video,
                protocol::kWsFlagConfig,
                0ULL,
                wall_us,
                cfg.config_bytes));
        }
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    if (active_conn_id_ == conn_id) {
        publish_status_locked("Video configured " + std::to_string(cfg.width) + "x" + std::to_string(cfg.height));
    }
}

void DirectReceiver::on_video_packet(
    std::uint64_t conn_id,
    std::uint64_t pts_us,
    bool is_keyframe,
    std::span<const std::byte> payload) {
    std::shared_ptr<native::NativeMediaSink> native_sink;
    std::shared_ptr<net::HttpWsServer> ws;
    bool became_live = false;
    std::string live_msg;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ != conn_id) return;
        ++snapshot_.metrics.video_frames;
        snapshot_.metrics.video_bytes += payload.size();
        if (snapshot_.state != watchdog::SessionState::Streaming) {
            snapshot_.state = watchdog::SessionState::Streaming;
            became_live = true;
            live_msg = (snapshot_.metrics.width > 0U && snapshot_.metrics.height > 0U)
                           ? ("Live " + std::to_string(snapshot_.metrics.width) + "x" +
                              std::to_string(snapshot_.metrics.height))
                           : std::string("Live");
        }
        native_sink = native_sink_;
        ws = ws_server_;
    }

    if (native_sink) {
        protocol::MediaPacketHeader hdr{};
        hdr.pts_us = pts_us;
        hdr.payload_size = static_cast<std::uint32_t>(payload.size());
        hdr.is_config = false;
        hdr.is_keyframe = is_keyframe;
        native_sink->on_video_packet(hdr, payload);
    }

    if (ws && ws->has_clients()) {
        const std::uint8_t flags = is_keyframe ? protocol::kWsFlagKeyFrame : 0U;
        auto env = protocol::build_media_envelope(
            protocol::WsMediaType::Video,
            flags,
            pts_us,
            platform::now_epoch_us(),
            payload);
        ws->broadcast_binary_envelope(env, !is_keyframe);
    }

    if (became_live) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ == conn_id) {
            publish_status_locked(live_msg);
        }
    }
}

void DirectReceiver::on_audio_config(
    std::uint64_t conn_id,
    const protocol::DirectAudioConfig& cfg) {
    std::shared_ptr<native::NativeMediaSink> native_sink;
    std::shared_ptr<net::HttpWsServer> ws;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    protocol::CodecId video_codec = protocol::CodecId::H264;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ != conn_id) return;
        snapshot_.metrics.audio_codec = cfg.codec;
        width = snapshot_.metrics.width;
        height = snapshot_.metrics.height;
        video_codec = snapshot_.metrics.video_codec.value_or(protocol::CodecId::H264);
        native_sink = native_sink_;
        ws = ws_server_;
    }

    if (native_sink) {
        native_sink->on_audio_codec(cfg.codec);
        if (cfg.codec != protocol::CodecId::Disabled && !cfg.config_bytes.empty()) {
            protocol::MediaPacketHeader hdr{};
            hdr.pts_us = 0;
            hdr.payload_size = static_cast<std::uint32_t>(cfg.config_bytes.size());
            hdr.is_config = true;
            native_sink->on_audio_packet(hdr, cfg.config_bytes);
        }
    }

    if (ws) {
        const auto wall_us = platform::now_epoch_us();
        if (width > 0U && height > 0U) {
            protocol::SessionMeta meta{.width = width, .height = height, .client_resized = false};
            ws->set_cached_geometry_frame(
                protocol::build_session_geometry_envelope(meta, video_codec, cfg.codec, wall_us));
        }
        if (cfg.codec != protocol::CodecId::Disabled && !cfg.config_bytes.empty()) {
            ws->set_cached_audio_config_frame(protocol::build_media_envelope(
                protocol::WsMediaType::Audio,
                protocol::kWsFlagConfig,
                0ULL,
                wall_us,
                cfg.config_bytes));
        }
    }
}

void DirectReceiver::on_audio_packet(
    std::uint64_t conn_id,
    std::uint64_t pts_us,
    std::span<const std::byte> payload) {
    std::shared_ptr<native::NativeMediaSink> native_sink;
    std::shared_ptr<net::HttpWsServer> ws;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_conn_id_ != conn_id) return;
        ++snapshot_.metrics.audio_packets;
        snapshot_.metrics.audio_bytes += payload.size();
        native_sink = native_sink_;
        ws = ws_server_;
    }

    if (native_sink) {
        protocol::MediaPacketHeader hdr{};
        hdr.pts_us = pts_us;
        hdr.payload_size = static_cast<std::uint32_t>(payload.size());
        hdr.is_config = false;
        native_sink->on_audio_packet(hdr, payload);
    }

    if (ws && ws->has_clients()) {
        auto env = protocol::build_media_envelope(
            protocol::WsMediaType::Audio,
            0U,
            pts_us,
            platform::now_epoch_us(),
            payload);
        ws->broadcast_binary_envelope(env, false);
    }
}

void DirectReceiver::notify_pairing_requested(const PendingPairingInfo& info) {
    if (callbacks_.on_pairing_requested) {
        callbacks_.on_pairing_requested(info);
    }
}

std::string DirectReceiver::preferred_video_codec() const {
    if (stream_options_.video_codec.has_value()) {
        return *stream_options_.video_codec;
    }
    // Negotiate H.264 by default so both native and browser/OBS decoders work without transcoding.
    return "h264";
}

std::uint32_t DirectReceiver::max_size_ceiling() const noexcept {
    return stream_options_.max_size.value_or(0U);
}

std::uint32_t DirectReceiver::max_fps_ceiling() const noexcept {
    return stream_options_.max_fps.value_or(0U);
}

void DirectReceiver::publish_status_locked(std::string_view message) {
    const auto reported_state =
        (snapshot_.state == watchdog::SessionState::Streaming && snapshot_.metrics.video_frames == 0U)
            ? watchdog::SessionState::Connecting
            : snapshot_.state;

    if (ws_server_) {
        std::ostringstream oss;
        oss << R"({"type":"status","listening":)" << (listening() ? "true" : "false")
            << R"(,"state":")" << watchdog::to_string(reported_state)
            << R"(","serial":")" << status::escape_json_string(snapshot_.device_id)
            << R"(","deviceName":")" << status::escape_json_string(snapshot_.device_name)
            << R"(","transport":")" << status::escape_json_string(snapshot_.transport)
            << R"(","width":)" << snapshot_.metrics.width
            << R"(,"height":)" << snapshot_.metrics.height
            << R"(,"videoCodec":")" << status::escape_json_string(status::codec_to_status_string(snapshot_.metrics.video_codec))
            << R"(","audioCodec":")" << status::escape_json_string(status::codec_to_status_string(snapshot_.metrics.audio_codec))
            << R"(","message":")" << status::escape_json_string(message) << R"("})";
        ws_server_->set_cached_status_json(oss.str());
    }
    if (native_sink_) {
        native_sink_->on_session_status(
            stopped_ ? "disconnected" : watchdog::to_string(reported_state),
            snapshot_.device_name,
            snapshot_.transport,
            message);
    }
    if (callbacks_.on_status_changed) {
        callbacks_.on_status_changed(snapshot_, message);
    }
}

void DirectReceiver::clear_active_session_locked(std::string_view status_message) {
    active_conn_id_ = 0;
    active_send_control_ = {};
    active_close_ = {};
    snapshot_ = DirectStatusSnapshot{};
    if (ws_server_) {
        ws_server_->clear_stream_caches();
    }
    if (native_sink_) {
        native_sink_->on_stream_reset();
    }
    publish_status_locked(status_message);
}

} // namespace works::dreamteam::xiascreen::direct
