#include "direct/direct_receiver.hpp"
#include "direct/pairing_store.hpp"
#include "direct/tls_identity.hpp"
#include "direct/usb_aoa_host.hpp"
#include "native/native_media_sink.hpp"
#include "net/http_ws_server.hpp"
#include "xiascreen/protocol/direct_protocol.hpp"

#include <asio.hpp>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace works::dreamteam::xiascreen::direct {
namespace {

class RecordingNativeSink final : public native::NativeMediaSink {
public:
    void on_session_status(
        std::string_view state,
        std::string_view device_name,
        std::string_view transport,
        std::string_view message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        last_state = std::string(state);
        last_device = std::string(device_name);
        last_transport = std::string(transport);
        last_message = std::string(message);
    }

    void on_video_format(protocol::CodecId codec, std::uint32_t w, std::uint32_t h) override {
        std::lock_guard<std::mutex> lock(mutex_);
        video_codec = codec;
        width = w;
        height = h;
    }

    void on_video_packet(const protocol::MediaPacketHeader& header, std::span<const std::byte> payload) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (header.is_config) {
            video_configs.emplace_back(payload.begin(), payload.end());
        } else {
            ++video_packets;
            last_video_pts = header.pts_us;
            last_video_key = header.is_keyframe;
        }
    }

    void on_audio_codec(protocol::CodecId codec) override {
        std::lock_guard<std::mutex> lock(mutex_);
        audio_codec = codec;
    }

    void on_audio_packet(const protocol::MediaPacketHeader& header, std::span<const std::byte> payload) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (header.is_config) {
            audio_configs.emplace_back(payload.begin(), payload.end());
        } else {
            ++audio_packets;
        }
    }

    void on_stream_reset() override {
        std::lock_guard<std::mutex> lock(mutex_);
        ++resets;
    }

    mutable std::mutex mutex_;
    std::string last_state;
    std::string last_device;
    std::string last_transport;
    std::string last_message;
    protocol::CodecId video_codec = protocol::CodecId::Disabled;
    protocol::CodecId audio_codec = protocol::CodecId::Disabled;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    int video_packets = 0;
    int audio_packets = 0;
    int resets = 0;
    std::uint64_t last_video_pts = 0;
    bool last_video_key = false;
    std::vector<std::vector<std::byte>> video_configs;
    std::vector<std::vector<std::byte>> audio_configs;
};

// Blocking loopback TLS 1.3 client helper strictly using certificate pinning.
class PinnedLoopbackClient {
public:
    PinnedLoopbackClient(std::uint16_t port, std::string expected_pin)
        : port_(port), expected_pin_(std::move(expected_pin)), sock_(io_) {}

    bool connect_and_handshake(std::string& error_out) {
        client_ctx_ = DirectIdentity::create_tls13_client_ctx(error_out);
        if (!client_ctx_) return false;

        tls_ = TlsSessionEngine::create(
            client_ctx_.get(),
            TlsSessionEngine::Role::Client,
            expected_pin_,
            error_out);
        if (!tls_) return false;

        std::error_code ec;
        sock_.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), port_), ec);
        if (ec) {
            error_out = ec.message();
            return false;
        }

        auto start = tls_->start_handshake();
        if (!write_raw(start.encrypted_to_send, error_out)) return false;

        std::array<std::byte, 16384> buf{};
        while (!tls_->handshake_complete()) {
            const std::size_t n = sock_.read_some(asio::buffer(buf), ec);
            if (ec || n == 0U) {
                error_out = ec ? ec.message() : "EOF during handshake";
                return false;
            }
            const auto res = tls_->feed_encrypted(std::span<const std::byte>{buf.data(), n});
            if (!write_raw(res.encrypted_to_send, error_out)) return false;
            if (res.failed) {
                error_out = res.error;
                return false;
            }
            if (!res.decrypted_plaintext.empty()) {
                rx_plain_.insert(rx_plain_.end(), res.decrypted_plaintext.begin(), res.decrypted_plaintext.end());
            }
        }
        return true;
    }

    bool send_frame(std::span<const std::byte> frame, std::string& error_out) {
        const auto enc = tls_->encrypt_plaintext(frame);
        if (enc.failed) {
            error_out = enc.error;
            return false;
        }
        return write_raw(enc.encrypted_to_send, error_out);
    }

    std::optional<std::string> read_control_json() {
        std::optional<std::string> out;
        protocol::DirectFrameDecoder dec(protocol::DirectFrameCallbacks{
            .on_control_json = [&](std::string_view j) {
                if (!out.has_value()) out = std::string(j);
            },
        });
        std::array<std::byte, 16384> buf{};
        for (int tries = 0; tries < 64 && !out.has_value(); ++tries) {
            if (!rx_plain_.empty()) {
                const std::size_t avail = rx_plain_.size();
                // Feed one byte at a time so we stop right after the first complete frame.
                for (std::size_t i = 0; i < avail; ++i) {
                    const std::byte b = rx_plain_[i];
                    if (!dec.feed(std::span<const std::byte>{&b, 1})) {
                        return std::nullopt;
                    }
                    if (out.has_value()) {
                        rx_plain_.erase(rx_plain_.begin(), rx_plain_.begin() + static_cast<std::ptrdiff_t>(i + 1));
                        return out;
                    }
                }
                rx_plain_.clear();
            }
            std::error_code ec;
            const std::size_t n = sock_.read_some(asio::buffer(buf), ec);
            if (ec || n == 0U) {
                return std::nullopt;
            }
            const auto res = tls_->feed_encrypted(std::span<const std::byte>{buf.data(), n});
            if (!res.encrypted_to_send.empty()) {
                std::string ignored;
                (void)write_raw(res.encrypted_to_send, ignored);
            }
            if (res.failed || res.peer_closed) {
                return std::nullopt;
            }
            rx_plain_.insert(rx_plain_.end(), res.decrypted_plaintext.begin(), res.decrypted_plaintext.end());
        }
        return out;
    }

    [[nodiscard]] std::string tls_version() const { return tls_ ? tls_->tls_version() : ""; }

    void close() {
        std::error_code ec;
        sock_.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        sock_.close(ec);
    }

private:
    bool write_raw(const std::vector<std::byte>& bytes, std::string& error_out) {
        if (bytes.empty()) return true;
        std::error_code ec;
        asio::write(sock_, asio::buffer(bytes), ec);
        if (ec) {
            error_out = ec.message();
            return false;
        }
        return true;
    }

    std::uint16_t port_;
    std::string expected_pin_;
    asio::io_context io_;
    asio::ip::tcp::socket sock_;
    SslCtxPtr client_ctx_;
    std::unique_ptr<TlsSessionEngine> tls_;
    std::vector<std::byte> rx_plain_;
};

[[nodiscard]] bool wait_for(const std::function<bool()>& pred, std::chrono::milliseconds timeout = std::chrono::milliseconds{2500}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return pred();
}

[[nodiscard]] std::string extract_str(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\":\"";
    const auto p = json.find(needle);
    if (p == std::string_view::npos) return {};
    const auto s = p + needle.size();
    const auto e = json.find('"', s);
    return e == std::string_view::npos ? std::string{} : std::string(json.substr(s, e - s));
}

TEST(DirectReceiverTest, Tls13PinningRejectsMismatchedCertificateAndNeverTrustsAll) {
    std::string err;
    auto id = DirectIdentity::create_ephemeral(err);
    ASSERT_TRUE(id.has_value()) << err;
    auto client_ctx = DirectIdentity::create_tls13_client_ctx(err);
    ASSERT_TRUE(client_ctx) << err;

    // Empty pin rejected at creation time.
    EXPECT_EQ(TlsSessionEngine::create(client_ctx.get(), TlsSessionEngine::Role::Client, "", err), nullptr);

    // Wrong 64-hex pin fails handshake.
    std::string wrong_pin(64U, '0');
    if (wrong_pin == id->cert_sha256_hex()) wrong_pin[0] = '1';

    auto server = TlsSessionEngine::create(id->server_ssl_ctx(), TlsSessionEngine::Role::Server, {}, err);
    auto client = TlsSessionEngine::create(client_ctx.get(), TlsSessionEngine::Role::Client, wrong_pin, err);
    ASSERT_TRUE(server && client);

    auto c_out = client->start_handshake();
    std::vector<std::byte> c2s = c_out.encrypted_to_send;
    bool client_failed = false;
    for (int round = 0; round < 10 && !client_failed; ++round) {
        auto s_res = server->feed_encrypted(c2s);
        auto c_res = client->feed_encrypted(s_res.encrypted_to_send);
        c2s = c_res.encrypted_to_send;
        if (c_res.failed) {
            client_failed = true;
            EXPECT_NE(c_res.error.find("fingerprint"), std::string::npos);
        }
    }
    EXPECT_TRUE(client_failed);
}

TEST(DirectReceiverTest, PairingStoreEnforcesSingleUseExpiryApprovalPersistenceAndForget) {
    const auto tmp_dir = std::filesystem::temp_directory_path() / ("xiascreen_pair_test_" + random_hex(6U));
    std::filesystem::create_directories(tmp_dir);
    const auto store_file = tmp_dir / "paired_devices.json";

    std::string err;
    auto id = DirectIdentity::load_or_create(tmp_dir, err);
    ASSERT_TRUE(id.has_value()) << err;

    // Reloading identity from disk yields the exact same pinned SHA-256 fingerprint.
    auto id_reloaded = DirectIdentity::load_or_create(tmp_dir, err);
    ASSERT_TRUE(id_reloaded.has_value()) << err;
    EXPECT_EQ(id->cert_sha256_hex(), id_reloaded->cert_sha256_hex());

    PairingStore store(store_file, id->pc_id(), "TestPC", id->cert_sha256_hex(), false);
    const auto t0 = std::chrono::steady_clock::now();
    const auto inv = store.create_invitation("127.0.0.1", 18766, std::chrono::seconds{60}, t0);
    EXPECT_NE(inv.uri.find("xiascreen://pair/v1?"), std::string::npos);
    EXPECT_NE(inv.uri.find(id->cert_sha256_hex()), std::string::npos);
    if (has_qrencode_support()) {
        EXPECT_FALSE(render_qr_terminal(inv.uri).empty());
        EXPECT_NE(render_qr_svg(inv.uri).find("<svg"), std::string::npos);
    }

    // Expired invitation rejected.
    EXPECT_FALSE(store.consume_invitation_token(inv.token, t0 + std::chrono::seconds{61}));
    // Valid token consumed ONCE; replay rejected.
    EXPECT_TRUE(store.consume_invitation_token(inv.token, t0 + std::chrono::seconds{10}));
    EXPECT_FALSE(store.consume_invitation_token(inv.token, t0 + std::chrono::seconds{11}));

    // Explicit PC approval required.
    ApprovalDecision got_decision = ApprovalDecision::Rejected;
    std::string issued_token;
    const std::string code = compute_verify_code(id->cert_sha256_hex(), "phone-1", "nonce-abc", inv.token);
    EXPECT_EQ(code.size(), 7U);
    EXPECT_EQ(code[3], '-');

    const auto req_id = store.submit_pending_pairing(
        "phone-1",
        "Pixel 9",
        code,
        true,
        [&](ApprovalDecision d, std::string tok) {
            got_decision = d;
            issued_token = std::move(tok);
        },
        t0);
    EXPECT_EQ(store.list_pending(t0).size(), 1U);
    EXPECT_TRUE(store.decide_pending_pairing(req_id, true));
    EXPECT_EQ(got_decision, ApprovalDecision::Approved);
    EXPECT_FALSE(issued_token.empty());

    // Raw token must NEVER be stored on disk (only SHA-256 hash).
    std::ifstream ifs(store_file);
    std::string disk_contents((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    EXPECT_EQ(disk_contents.find(issued_token), std::string::npos);
    EXPECT_NE(disk_contents.find(sha256_hex(issued_token)), std::string::npos);

    // Reloading PairingStore verifies the persistent device and rejects wrong tokens.
    PairingStore reloaded(store_file, id->pc_id(), "TestPC", id->cert_sha256_hex(), false);
    EXPECT_TRUE(reloaded.authenticate_device("phone-1", issued_token).has_value());
    EXPECT_FALSE(reloaded.authenticate_device("phone-1", "wrong-token").has_value());

    // Forget removes trust permanently.
    EXPECT_TRUE(reloaded.forget_device("phone-1"));
    EXPECT_FALSE(reloaded.authenticate_device("phone-1", issued_token).has_value());

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

TEST(DirectReceiverTest, ListenerCanStopFailToRebindAndResumeWithoutRevivingTemporaryTrust) {
    asio::io_context io;
    std::string err;
    auto id = DirectIdentity::create_ephemeral(err);
    ASSERT_TRUE(id) << err;
    auto store = std::make_shared<PairingStore>(
        std::filesystem::path{}, id->pc_id(), "PC", id->cert_sha256_hex());
    auto sink = std::make_shared<RecordingNativeSink>();
    using Tcp = asio::ip::tcp;
    const auto loopback = asio::ip::address_v4::loopback();
    Tcp::acceptor blocker(io, {loopback, 0});
    const auto endpoint = blocker.local_endpoint();
    const auto receiver = std::make_shared<DirectReceiver>(
        io, "127.0.0.1", endpoint.port(), std::move(*id), store, session::StreamOptions{}, nullptr, sink);
    EXPECT_FALSE(receiver->start(err));
    EXPECT_FALSE(receiver->listening());
    blocker.close();
    ASSERT_TRUE(receiver->start(err)) << err;
    ASSERT_TRUE(receiver->start(err)) << err;
    EXPECT_TRUE(receiver->listening());
    auto invite = store->create_invitation("127.0.0.1", receiver->bound_port());
    for (const bool remember : {true, false}) {
        const auto req = store->submit_pending_pairing(remember ? "saved" : "temp", "Phone", "123456", remember, {});
        ASSERT_TRUE(store->decide_pending_pairing(req, true));
    }
    const auto pending = store->submit_pending_pairing("pending", "Phone", "654321", false, {});
    std::string session_id;
    ASSERT_TRUE(receiver->try_activate_session(1, store->list_paired_devices().back(), "wifi", session_id,
                                               {}, {}, err));
    receiver->stop(DirectReceiver::StopReason::Reconnect);
    EXPECT_EQ(store->list_paired_devices().size(), 2U);
    EXPECT_FALSE(store->consume_invitation_token(invite.token));
    ASSERT_TRUE(receiver->start(err)) << err;
    receiver->stop();
    receiver->stop();
    EXPECT_FALSE(receiver->listening());
    EXPECT_EQ(receiver->bound_port(), 0);
    EXPECT_FALSE(receiver->has_active_session());
    EXPECT_EQ(sink->last_state, "disconnected");
    EXPECT_FALSE(store->consume_invitation_token(invite.token));
    EXPECT_FALSE(store->decide_pending_pairing(pending, true));
    ASSERT_EQ(store->list_paired_devices().size(), 1U);
    EXPECT_EQ(store->list_paired_devices().front().device_id, "saved");
    std::error_code ec;
    Tcp::socket closed(io);
    closed.connect(endpoint, ec);
    EXPECT_TRUE(ec);
    // Restart before old accept and timer cancellation handlers have run.
    ASSERT_TRUE(receiver->start(err)) << err;
    Tcp::socket client(io);
    client.connect(endpoint, ec);
    EXPECT_FALSE(ec);
    io.poll();
    EXPECT_TRUE(receiver->listening());
    receiver->stop();
    io.poll();
}

TEST(DirectReceiverTest, EndToEndLoopbackTls13PairingAuthMediaAndForget) {
    asio::io_context io;
    auto work = asio::make_work_guard(io);

    std::string err;
    auto id = DirectIdentity::create_ephemeral(err);
    ASSERT_TRUE(id.has_value()) << err;
    const std::string pc_fp = id->cert_sha256_hex();

    auto store = std::make_shared<PairingStore>(
        std::filesystem::path{}, id->pc_id(), "DevPC", pc_fp, false);
    auto ws_server = std::make_shared<net::HttpWsServer>(io, "127.0.0.1", 0, net::HttpWsCallbacks{});
    ASSERT_TRUE(ws_server->start(err)) << err;
    auto native_sink = std::make_shared<RecordingNativeSink>();

    std::mutex req_mutex;
    std::optional<PendingPairingInfo> last_req;

    auto receiver = std::make_shared<DirectReceiver>(
        io,
        "127.0.0.1",
        0,
        std::move(*id),
        store,
        session::StreamOptions{},
        ws_server,
        native_sink,
        DirectReceiverCallbacks{
            .on_pairing_requested =
                [&](const PendingPairingInfo& info) {
                    std::lock_guard<std::mutex> lock(req_mutex);
                    last_req = info;
                },
        });
    ASSERT_TRUE(receiver->start(err)) << err;
    const std::uint16_t port = receiver->bound_port();
    ASSERT_NE(port, 0U);

    std::jthread io_thread([&io]() { io.run(); });

    // 1. Unauthenticated media attempt is rejected immediately.
    {
        PinnedLoopbackClient unauth(port, pc_fp);
        ASSERT_TRUE(unauth.connect_and_handshake(err)) << err;
        EXPECT_EQ(unauth.tls_version(), "TLSv1.3");
        const std::vector<std::byte> dummy{std::byte{0x00}, std::byte{0x01}};
        ASSERT_TRUE(unauth.send_frame(protocol::encode_direct_video_packet(1000, true, dummy), err));
        EXPECT_FALSE(unauth.read_control_json().has_value());
        EXPECT_EQ(receiver->status_snapshot().metrics.video_frames, 0U);
    }

    // 2. Pair with single-use invitation + explicit PC approval.
    const auto inv = store->create_invitation("127.0.0.1", port);
    std::string device_token;
    {
        PinnedLoopbackClient pair_client(port, pc_fp);
        ASSERT_TRUE(pair_client.connect_and_handshake(err)) << err;
        const std::string req_json =
            R"({"type":"pair_request","deviceId":"android-01","deviceName":"Infinix Test","inviteToken":")" +
            inv.token + R"(","clientNonce":"nonce123456","remember":true})";
        ASSERT_TRUE(pair_client.send_frame(protocol::encode_direct_control_json(req_json), err));

        const auto challenge = pair_client.read_control_json();
        ASSERT_TRUE(challenge.has_value());
        const std::string expected_code = compute_verify_code(pc_fp, "android-01", "nonce123456", inv.token);
        EXPECT_EQ(extract_str(*challenge, "verifyCode"), expected_code);

        ASSERT_TRUE(wait_for([&]() {
            std::lock_guard<std::mutex> lock(req_mutex);
            return last_req.has_value();
        }));
        std::string pending_id;
        {
            std::lock_guard<std::mutex> lock(req_mutex);
            EXPECT_EQ(last_req->verify_code, expected_code);
            pending_id = last_req->request_id;
        }
        ASSERT_TRUE(store->decide_pending_pairing(pending_id, true));

        const auto result = pair_client.read_control_json();
        ASSERT_TRUE(result.has_value());
        EXPECT_NE(result->find(R"("approved":true)"), std::string::npos);
        device_token = extract_str(*result, "deviceToken");
        ASSERT_FALSE(device_token.empty());
        pair_client.close();
    }

    // 3. Authenticated streaming feeds NativeMediaSink directly without transcoding.
    {
        PinnedLoopbackClient sender(port, pc_fp);
        ASSERT_TRUE(sender.connect_and_handshake(err)) << err;
        const std::string auth_json =
            R"({"type":"auth_request","deviceId":"android-01","deviceToken":")" +
            device_token + R"(","transport":"wifi"})";
        ASSERT_TRUE(sender.send_frame(protocol::encode_direct_control_json(auth_json), err));

        const auto auth_resp = sender.read_control_json();
        ASSERT_TRUE(auth_resp.has_value());
        EXPECT_NE(auth_resp->find(R"("ok":true)"), std::string::npos);
        EXPECT_EQ(extract_str(*auth_resp, "preferredVideoCodec"), "h264");

        // Second device cannot hijack the active session.
        PinnedLoopbackClient intruder(port, pc_fp);
        ASSERT_TRUE(intruder.connect_and_handshake(err)) << err;
        ASSERT_TRUE(intruder.send_frame(protocol::encode_direct_control_json(auth_json), err));
        const auto intruder_resp = intruder.read_control_json();
        ASSERT_TRUE(intruder_resp.has_value());
        EXPECT_NE(intruder_resp->find(R"("ok":false)"), std::string::npos);
        intruder.close();

        // Send H.264 config + keyframe + OpusHead + Opus frame.
        const std::vector<std::byte> sps{std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x67}, std::byte{0x42}};
        const std::vector<std::byte> idr{std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x01}, std::byte{0x65}, std::byte{0x88}};
        std::vector<std::byte> opus_head(19, std::byte{0});
        const char* magic = "OpusHead";
        for (std::size_t i = 0; i < 8; ++i) opus_head[i] = static_cast<std::byte>(magic[i]);
        opus_head[8] = std::byte{1};
        opus_head[9] = std::byte{2};
        const std::vector<std::byte> opus_pkt{std::byte{0xF8}, std::byte{0x11}, std::byte{0x22}};

        ASSERT_TRUE(sender.send_frame(protocol::encode_direct_video_config(protocol::CodecId::H264, 1920, 1080, sps), err));
        ASSERT_TRUE(sender.send_frame(protocol::encode_direct_video_packet(16667ULL, true, idr), err));
        ASSERT_TRUE(sender.send_frame(protocol::encode_direct_audio_config(protocol::CodecId::Opus, opus_head), err));
        ASSERT_TRUE(sender.send_frame(protocol::encode_direct_audio_packet(20000ULL, opus_pkt), err));

        ASSERT_TRUE(wait_for([&]() {
            std::lock_guard<std::mutex> lock(native_sink->mutex_);
            return native_sink->video_packets == 1 && native_sink->audio_packets == 1;
        }));
        {
            std::lock_guard<std::mutex> lock(native_sink->mutex_);
            EXPECT_EQ(native_sink->video_codec, protocol::CodecId::H264);
            EXPECT_EQ(native_sink->audio_codec, protocol::CodecId::Opus);
            EXPECT_EQ(native_sink->width, 1920U);
            EXPECT_EQ(native_sink->height, 1080U);
            EXPECT_EQ(native_sink->last_video_pts, 16667ULL);
            EXPECT_TRUE(native_sink->last_video_key);
            EXPECT_EQ(native_sink->last_transport, "wifi");
        }

        // Request keyframe arrives over TLS.
        receiver->request_keyframe();
        bool saw_keyframe_req = false;
        for (int i = 0; i < 5 && !saw_keyframe_req; ++i) {
            const auto msg = sender.read_control_json();
            if (msg && msg->find("request_keyframe") != std::string::npos) {
                saw_keyframe_req = true;
            }
        }
        EXPECT_TRUE(saw_keyframe_req);

        // Forgetting the paired device disconnects immediately and blocks reconnection.
        EXPECT_TRUE(receiver->forget_device_and_disconnect("android-01"));
        ASSERT_TRUE(wait_for([&]() {
            return receiver->status_snapshot().state == watchdog::SessionState::Idle;
        }));
        sender.close();
    }

    // Forgotten device cannot re-authenticate.
    {
        PinnedLoopbackClient revoked(port, pc_fp);
        ASSERT_TRUE(revoked.connect_and_handshake(err)) << err;
        const std::string auth_json =
            R"({"type":"auth_request","deviceId":"android-01","deviceToken":")" +
            device_token + R"(","transport":"wifi"})";
        ASSERT_TRUE(revoked.send_frame(protocol::encode_direct_control_json(auth_json), err));
        const auto resp = revoked.read_control_json();
        ASSERT_TRUE(resp.has_value());
        EXPECT_NE(resp->find(R"("ok":false)"), std::string::npos);
        revoked.close();
    }

    receiver->stop();
    ws_server->stop();
    work.reset();
    io.stop();
}

TEST(DirectReceiverTest, UsbAoaProtocolHelpersAndMemoryBioTlsTransportEnforcement) {
    EXPECT_TRUE(is_aoa_data_device(0x18D1U, 0x2D00U));
    EXPECT_TRUE(is_aoa_data_device(0x18D1U, 0x2D01U));
    EXPECT_FALSE(is_aoa_data_device(0x18D1U, 0x2D02U)); // AOA audio PID excluded
    EXPECT_FALSE(is_aoa_data_device(0x18D1U, 0x4EE7U)); // Plain ADB PID excluded

    asio::io_context io;
    std::string err;
    auto id = DirectIdentity::create_ephemeral(err);
    ASSERT_TRUE(id.has_value()) << err;
    const std::string pc_fp = id->cert_sha256_hex();

    auto store = std::make_shared<PairingStore>(
        std::filesystem::path{}, id->pc_id(), "UsbPC", pc_fp, true);
    auto native_sink = std::make_shared<RecordingNativeSink>();
    auto receiver = std::make_shared<DirectReceiver>(
        io, "127.0.0.1", 0, std::move(*id), store, session::StreamOptions{}, nullptr, native_sink);

    // Pre-pair one phone via PairingStore.
    const auto inv = store->create_invitation("127.0.0.1", 18766);
    ASSERT_TRUE(store->consume_invitation_token(inv.token));
    std::string token;
    (void)store->submit_pending_pairing("usb-phone", "UsbDevice", "123-456", false, [&](ApprovalDecision, std::string t) {
        token = std::move(t);
    });
    ASSERT_FALSE(token.empty());

    class MemoryPipeLink final : public DirectByteLink {
    public:
        bool write_bytes(std::span<const std::byte> data) override {
            if (closed) return false;
            out.insert(out.end(), data.begin(), data.end());
            return true;
        }
        void close() override { closed = true; }
        std::vector<std::byte> out;
        bool closed = false;
    };

    auto link = std::make_shared<MemoryPipeLink>();
    auto peer = receiver->attach_byte_link(ChannelKind::UsbAoa, link, err);
    ASSERT_TRUE(peer) << err;

    auto client_ctx = DirectIdentity::create_tls13_client_ctx(err);
    auto client_tls = TlsSessionEngine::create(client_ctx.get(), TlsSessionEngine::Role::Client, pc_fp, err);
    ASSERT_TRUE(client_tls) << err;

    auto c_res = client_tls->start_handshake();
    for (int i = 0; i < 8 && !client_tls->handshake_complete(); ++i) {
        peer->feed_encrypted_bytes(c_res.encrypted_to_send);
        std::vector<std::byte> from_server = std::move(link->out);
        link->out.clear();
        c_res = client_tls->feed_encrypted(from_server);
        ASSERT_FALSE(c_res.failed) << c_res.error;
    }
    ASSERT_TRUE(client_tls->handshake_complete());
    if (!c_res.encrypted_to_send.empty()) {
        // Deliver client TLS 1.3 Finished record to the server before sending application frames.
        peer->feed_encrypted_bytes(c_res.encrypted_to_send);
    }

    // Claiming "usb_aoa" on an AOA link authenticates cleanly as transport="usb".
    const auto auth_frame = protocol::encode_direct_control_json(
        R"({"type":"auth_request","deviceId":"usb-phone","deviceToken":")" + token + R"(","transport":"usb_aoa"})");
    auto enc = client_tls->encrypt_plaintext(auth_frame);
    ASSERT_FALSE(enc.failed);
    peer->feed_encrypted_bytes(enc.encrypted_to_send);

    auto dec_resp = client_tls->feed_encrypted(link->out);
    link->out.clear();
    ASSERT_FALSE(dec_resp.failed) << dec_resp.error;
    EXPECT_EQ(receiver->status_snapshot().transport, "usb");
    EXPECT_EQ(receiver->status_snapshot().transport_mode, "usb_aoa");
    peer->close();

    // Forged "wifi" transport claim on a USB AOA link must be rejected.
    auto bad_link = std::make_shared<MemoryPipeLink>();
    auto bad_peer = receiver->attach_byte_link(ChannelKind::UsbAoa, bad_link, err);
    ASSERT_TRUE(bad_peer) << err;
    auto bad_client = TlsSessionEngine::create(client_ctx.get(), TlsSessionEngine::Role::Client, pc_fp, err);
    auto bc = bad_client->start_handshake();
    for (int i = 0; i < 8 && !bad_client->handshake_complete(); ++i) {
        bad_peer->feed_encrypted_bytes(bc.encrypted_to_send);
        std::vector<std::byte> from_server = std::move(bad_link->out);
        bad_link->out.clear();
        bc = bad_client->feed_encrypted(from_server);
    }
    if (!bc.encrypted_to_send.empty()) {
        bad_peer->feed_encrypted_bytes(bc.encrypted_to_send);
    }
    const auto bad_auth = protocol::encode_direct_control_json(
        R"({"type":"auth_request","deviceId":"usb-phone","deviceToken":")" + token + R"(","transport":"wifi"})");
    bad_peer->feed_encrypted_bytes(bad_client->encrypt_plaintext(bad_auth).encrypted_to_send);
    EXPECT_TRUE(bad_link->closed);
    EXPECT_EQ(receiver->status_snapshot().state, watchdog::SessionState::Idle);
}

TEST(DirectReceiverTest, TargetedAoaParserAndPortTopologyMatchingEnforceStrictIsolation) {
    const auto t = parse_aoa_target("2:15");
    ASSERT_TRUE(t.has_value());
    EXPECT_EQ(t->bus, 2U);
    EXPECT_EQ(t->address, 15U);
    EXPECT_FALSE(parse_aoa_target("0:1").has_value());
    EXPECT_FALSE(parse_aoa_target("1:0").has_value());
    EXPECT_FALSE(parse_aoa_target("1:128").has_value());
    EXPECT_FALSE(parse_aoa_target("256:1").has_value());
    EXPECT_FALSE(parse_aoa_target("1:2:3").has_value());
    EXPECT_FALSE(parse_aoa_target("abc:1").has_value());

    const PhysicalUsbLocation loc{2U, {1U, 4U}};
    EXPECT_TRUE(matches_reenumerated_location(loc, 2U, std::array<std::uint8_t, 2>{1U, 4U}));
    EXPECT_FALSE(matches_reenumerated_location(loc, 2U, std::array<std::uint8_t, 2>{1U, 3U}));
    EXPECT_FALSE(matches_reenumerated_location(loc, 3U, std::array<std::uint8_t, 2>{1U, 4U}));
    EXPECT_FALSE(matches_reenumerated_location(loc, 2U, std::array<std::uint8_t, 1>{1U}));
    EXPECT_FALSE(matches_reenumerated_location(PhysicalUsbLocation{2U, {}}, 2U, std::array<std::uint8_t, 1>{1U}));
    EXPECT_EQ(format_port_path(loc.port_path), "1.4");
}

TEST(DirectReceiverTest, SessionOnlyTrustExpiresRevokesOnDisconnectAndNeverResurrectsPersistentEntry) {
    const auto tmp_dir = std::filesystem::temp_directory_path() / ("xiascreen_sessonly_" + random_hex(6U));
    std::filesystem::create_directories(tmp_dir);
    const auto store_file = tmp_dir / "paired_devices.json";

    std::string err;
    auto id = DirectIdentity::load_or_create(tmp_dir, err);
    ASSERT_TRUE(id.has_value()) << err;

    PairingStore store(store_file, id->pc_id(), "PC", id->cert_sha256_hex(), false);
    const auto t0 = std::chrono::steady_clock::now();

    // Pair persistently first.
    const auto inv1 = store.create_invitation("127.0.0.1", 18766, std::chrono::seconds{60}, t0);
    ASSERT_TRUE(store.consume_invitation_token(inv1.token, t0));
    std::string persistent_tok;
    const auto req1 = store.submit_pending_pairing(
        "dev-x", "Phone", "111-111", true, [&](ApprovalDecision, std::string t) { persistent_tok = std::move(t); }, t0);
    ASSERT_TRUE(store.decide_pending_pairing(req1, true));
    ASSERT_FALSE(persistent_tok.empty());
    EXPECT_TRUE(store.authenticate_device("dev-x", persistent_tok, t0).has_value());

    // Re-pair same device as session-only -> old persistent entry must be erased from disk immediately!
    const auto inv2 = store.create_invitation("127.0.0.1", 18766, std::chrono::seconds{60}, t0);
    ASSERT_TRUE(store.consume_invitation_token(inv2.token, t0));
    std::string session_tok;
    const auto req2 = store.submit_pending_pairing(
        "dev-x", "Phone", "222-222", false, [&](ApprovalDecision, std::string t) { session_tok = std::move(t); }, t0);
    ASSERT_TRUE(store.decide_pending_pairing(req2, true));
    ASSERT_FALSE(session_tok.empty());

    // Reloading from disk MUST NOT resurrect the old persistent credential!
    PairingStore reloaded(store_file, id->pc_id(), "PC", id->cert_sha256_hex(), false);
    EXPECT_FALSE(reloaded.authenticate_device("dev-x", persistent_tok, t0).has_value());
    EXPECT_FALSE(reloaded.authenticate_device("dev-x", session_tok, t0).has_value());

    // Unused session-only token expires after kSessionOnlyUnusedTtl.
    EXPECT_TRUE(store.authenticate_device("dev-x", session_tok, t0 + std::chrono::seconds{10}).has_value());
    EXPECT_FALSE(store.authenticate_device("dev-x", session_tok, t0 + kSessionOnlyUnusedTtl + std::chrono::seconds{1}).has_value());

    // While a session-only stream is actively connected, it must NOT expire mid-stream past 120s.
    store.mark_session_only_active("dev-x");
    store.expire_stale_pending(t0 + kSessionOnlyUnusedTtl + std::chrono::seconds{60});
    EXPECT_TRUE(store.authenticate_device("dev-x", session_tok, t0 + kSessionOnlyUnusedTtl + std::chrono::seconds{60}).has_value());

    // On an unexpected brief interruption, grant gets a short bounded reconnect grace window, then expires.
    const auto drop_t = t0 + std::chrono::seconds{300};
    store.begin_session_only_reconnect_grace("dev-x", drop_t);
    EXPECT_TRUE(store.authenticate_device("dev-x", session_tok, drop_t + std::chrono::seconds{5}).has_value());
    EXPECT_FALSE(
        store.authenticate_device("dev-x", session_tok, drop_t + kSessionOnlyReconnectGrace + std::chrono::seconds{1})
            .has_value());

    // Explicit Stop/Forget revokes session-only immediately (0s grace).
    store.mark_session_only_active("dev-x");
    store.revoke_session_only_device("dev-x");
    EXPECT_FALSE(store.authenticate_device("dev-x", session_tok, drop_t).has_value());

    // End-to-end DirectReceiver verification: brief unexpected socket drop allows resume,
    // while explicit stop_session revokes session-only trust immediately.
    {
        asio::io_context io;
        auto work = asio::make_work_guard(io);
        auto live_id = DirectIdentity::create_ephemeral(err);
        ASSERT_TRUE(live_id.has_value()) << err;
        const std::string fp = live_id->cert_sha256_hex();
        auto live_store = std::make_shared<PairingStore>(std::filesystem::path{}, live_id->pc_id(), "PC", fp, true);
        auto live_inv = live_store->create_invitation("127.0.0.1", 18766);
        ASSERT_TRUE(live_store->consume_invitation_token(live_inv.token));
        std::string tok;
        (void)live_store->submit_pending_pairing(
            "temp-phone", "Temp", "333-333", false, [&](ApprovalDecision, std::string t) { tok = std::move(t); });
        ASSERT_FALSE(tok.empty());

        auto receiver = std::make_shared<DirectReceiver>(
            io, "127.0.0.1", 0, std::move(*live_id), live_store, session::StreamOptions{}, nullptr, nullptr);
        ASSERT_TRUE(receiver->start(err)) << err;
        const std::uint16_t port = receiver->bound_port();
        std::jthread io_thread([&io]() { io.run(); });

        const std::string auth_json =
            R"({"type":"auth_request","deviceId":"temp-phone","deviceToken":")" + tok + R"(","transport":"wifi"})";

        // 1) Connect, authenticate, then drop socket abruptly (simulating short Wi-Fi hiccup).
        {
            PinnedLoopbackClient c1(port, fp);
            ASSERT_TRUE(c1.connect_and_handshake(err)) << err;
            ASSERT_TRUE(c1.send_frame(protocol::encode_direct_control_json(auth_json), err));
            const auto r1 = c1.read_control_json();
            ASSERT_TRUE(r1.has_value());
            EXPECT_NE(r1->find(R"("ok":true)"), std::string::npos);
            c1.close();
        }
        ASSERT_TRUE(wait_for([&]() { return !receiver->has_active_session(); }));

        // 2) Immediate reconnect within grace window MUST succeed!
        {
            PinnedLoopbackClient c2(port, fp);
            ASSERT_TRUE(c2.connect_and_handshake(err)) << err;
            ASSERT_TRUE(c2.send_frame(protocol::encode_direct_control_json(auth_json), err));
            const auto r2 = c2.read_control_json();
            ASSERT_TRUE(r2.has_value());
            EXPECT_NE(r2->find(R"("ok":true)"), std::string::npos);

            // 3) Explicit stop_session revokes session-only trust immediately (0s grace).
            ASSERT_TRUE(c2.send_frame(protocol::encode_direct_control_json(R"({"type":"stop_session"})"), err));
            c2.close();
        }
        ASSERT_TRUE(wait_for([&]() { return !receiver->has_active_session(); }));

        // 4) Subsequent reconnect after explicit stop_session MUST be rejected.
        {
            PinnedLoopbackClient c3(port, fp);
            ASSERT_TRUE(c3.connect_and_handshake(err)) << err;
            ASSERT_TRUE(c3.send_frame(protocol::encode_direct_control_json(auth_json), err));
            const auto r3 = c3.read_control_json();
            ASSERT_TRUE(r3.has_value());
            EXPECT_NE(r3->find(R"("ok":false)"), std::string::npos);
            c3.close();
        }

        receiver->stop();
        work.reset();
        io.stop();
    }

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

TEST(DirectReceiverTest, FirstTimePairingWorksDirectlyOverUsbAoaAndHttpAdminGuardsHostOriginWs) {
    asio::io_context io;
    auto work = asio::make_work_guard(io);
    std::string err;

    auto id = DirectIdentity::create_ephemeral(err);
    ASSERT_TRUE(id.has_value()) << err;
    const std::string pc_fp = id->cert_sha256_hex();

    auto store = std::make_shared<PairingStore>(std::filesystem::path{}, id->pc_id(), "GuardPC", pc_fp, false);
    auto ws_server = std::make_shared<net::HttpWsServer>(
        io,
        "127.0.0.1",
        0,
        net::HttpWsCallbacks{
            .build_pair_html = []() { return std::string("<html>ok</html>"); },
            .build_pair_json = []() { return std::string(R"({"ok":true})"); },
            .on_pair_action = [](std::string_view, std::string_view) {
                return std::pair<std::string, std::string>{"200 OK", R"({"ok":true})"};
            },
        });
    ASSERT_TRUE(ws_server->start(err)) << err;
    const std::uint16_t http_port = ws_server->bound_port();

    std::jthread io_thread([&io]() { io.run(); });

    auto raw_http = [&](std::string_view req) {
        asio::io_context cio;
        asio::ip::tcp::socket s(cio);
        s.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), http_port));
        asio::write(s, asio::buffer(req));
        std::string out;
        std::array<char, 2048> buf{};
        std::error_code ec;
        while (true) {
            const std::size_t n = s.read_some(asio::buffer(buf), ec);
            if (n > 0U) out.append(buf.data(), n);
            if (ec) break;
        }
        return out;
    };

    const std::string valid_host = "127.0.0.1:" + std::to_string(http_port);
    // Valid loopback /pair GET passes with strict no-store + frame-ancestors headers.
    const auto ok_pair = raw_http("GET /pair HTTP/1.1\r\nHost: " + valid_host + "\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(ok_pair.starts_with("HTTP/1.1 200 OK"));
    EXPECT_NE(ok_pair.find("Cache-Control: no-store"), std::string::npos);
    EXPECT_NE(ok_pair.find("X-Frame-Options: DENY"), std::string::npos);

    // DNS-rebinding Host header rejected on /pair and /api/pair/status.
    const auto bad_host = raw_http("GET /api/pair/status HTTP/1.1\r\nHost: evil.example\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(bad_host.starts_with("HTTP/1.1 403 Forbidden"));

    // Cross-origin POST /api/pair/approve rejected (CSRF guard).
    const auto csrf_post = raw_http(
        "POST /api/pair/approve?id=1 HTTP/1.1\r\nHost: " + valid_host +
        "\r\nOrigin: https://attacker.example\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(csrf_post.starts_with("HTTP/1.1 403 Forbidden"));

    // Cross-site Sec-Fetch-Site rejected on POST /api/pair/new.
    const auto fetch_site = raw_http(
        "POST /api/pair/new HTTP/1.1\r\nHost: " + valid_host +
        "\r\nSec-Fetch-Site: cross-site\r\nConnection: close\r\n\r\n");
    EXPECT_TRUE(fetch_site.starts_with("HTTP/1.1 403 Forbidden"));

    // Cross-origin WebSocket hijack (/ws) rejected with 403 Forbidden!
    const auto cswsh = raw_http(
        "GET /ws HTTP/1.1\r\nHost: " + valid_host +
        "\r\nOrigin: https://evil.example\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
    EXPECT_TRUE(cswsh.starts_with("HTTP/1.1 403 Forbidden"));

    // First-time pairing over USB AOA memory-BIO TLS 1.3 (zero Wi-Fi/TCP dependency!).
    auto receiver = std::make_shared<DirectReceiver>(
        io, "127.0.0.1", 0, std::move(*id), store, session::StreamOptions{}, ws_server, nullptr);
    const auto inv = store->create_invitation("127.0.0.1", 18766);

    class PipeLink final : public DirectByteLink {
    public:
        bool write_bytes(std::span<const std::byte> data) override {
            if (closed) return false;
            out.insert(out.end(), data.begin(), data.end());
            return true;
        }
        void close() override { closed = true; }
        std::vector<std::byte> out;
        bool closed = false;
    };
    auto link = std::make_shared<PipeLink>();
    auto peer = receiver->attach_byte_link(ChannelKind::UsbAoa, link, err);
    ASSERT_TRUE(peer) << err;

    auto client_ctx = DirectIdentity::create_tls13_client_ctx(err);
    auto client_tls = TlsSessionEngine::create(client_ctx.get(), TlsSessionEngine::Role::Client, pc_fp, err);
    auto c = client_tls->start_handshake();
    for (int i = 0; i < 8 && !client_tls->handshake_complete(); ++i) {
        peer->feed_encrypted_bytes(c.encrypted_to_send);
        auto srv = std::move(link->out);
        link->out.clear();
        c = client_tls->feed_encrypted(srv);
    }
    ASSERT_TRUE(client_tls->handshake_complete());
    if (!c.encrypted_to_send.empty()) peer->feed_encrypted_bytes(c.encrypted_to_send);

    const auto pair_req = protocol::encode_direct_control_json(
        R"({"type":"pair_request","deviceId":"aoa-phone","deviceName":"AOA Phone","inviteToken":")" +
        inv.token + R"(","clientNonce":"aoanonce99","remember":false})");
    peer->feed_encrypted_bytes(client_tls->encrypt_plaintext(pair_req).encrypted_to_send);
    auto challenge_plain = client_tls->feed_encrypted(link->out);
    link->out.clear();
    ASSERT_FALSE(challenge_plain.decrypted_plaintext.empty());

    const auto pending = store->list_pending();
    ASSERT_EQ(pending.size(), 1U);
    ASSERT_TRUE(store->decide_pending_pairing(pending[0].request_id, true));

    auto approved_plain = client_tls->feed_encrypted(link->out);
    link->out.clear();
    std::string approved_json(
        reinterpret_cast<const char*>(approved_plain.decrypted_plaintext.data() + protocol::kDirectFrameHeaderBytes),
        approved_plain.decrypted_plaintext.size() - protocol::kDirectFrameHeaderBytes);
    EXPECT_NE(approved_json.find(R"("approved":true)"), std::string::npos);

    peer->close();
    ws_server->stop();
    work.reset();
    io.stop();
}

TEST(DirectReceiverTest, RejectsUnverifiedUsbNetClaimOnTcpAndBoundsUnauthenticatedPeersAndSupportsProbe) {
    asio::io_context io;
    auto work = asio::make_work_guard(io);
    std::string err;

    auto id = DirectIdentity::create_ephemeral(err);
    ASSERT_TRUE(id.has_value()) << err;
    const std::string pc_fp = id->cert_sha256_hex();

    auto store = std::make_shared<PairingStore>(std::filesystem::path{}, id->pc_id(), "ProbePC", pc_fp, true);
    const auto inv = store->create_invitation("127.0.0.1", 18766);
    ASSERT_TRUE(store->consume_invitation_token(inv.token));
    std::string token;
    (void)store->submit_pending_pairing("p-1", "Phone1", "111-222", true, [&](ApprovalDecision, std::string t) {
        token = std::move(t);
    });
    ASSERT_FALSE(token.empty());

    auto receiver = std::make_shared<DirectReceiver>(
        io, "127.0.0.1", 0, std::move(*id), store, session::StreamOptions{}, nullptr, nullptr);
    ASSERT_TRUE(receiver->start(err)) << err;
    const std::uint16_t port = receiver->bound_port();
    std::jthread io_thread([&io]() { io.run(); });

    // 1. Authenticated probe_request succeeds for paired wifi route without starting a stream.
    {
        PinnedLoopbackClient probe(port, pc_fp);
        ASSERT_TRUE(probe.connect_and_handshake(err)) << err;
        ASSERT_TRUE(probe.send_frame(
            protocol::encode_direct_control_json(
                R"({"type":"probe_request","deviceId":"p-1","deviceToken":")" + token + R"(","transport":"wifi"})"),
            err));
        const auto resp = probe.read_control_json();
        ASSERT_TRUE(resp.has_value());
        EXPECT_NE(resp->find(R"("ok":true)"), std::string::npos);
        EXPECT_EQ(receiver->status_snapshot().state, watchdog::SessionState::Idle);
        probe.close();
    }

    // 2. Claiming "usb_net" on non-USB TCP interface (loopback) is rejected by server-side interface verification.
    {
        PinnedLoopbackClient fake_usb(port, pc_fp);
        ASSERT_TRUE(fake_usb.connect_and_handshake(err)) << err;
        ASSERT_TRUE(fake_usb.send_frame(
            protocol::encode_direct_control_json(
                R"({"type":"auth_request","deviceId":"p-1","deviceToken":")" + token + R"(","transport":"usb_net"})"),
            err));
        const auto resp = fake_usb.read_control_json();
        ASSERT_TRUE(resp.has_value());
        EXPECT_NE(resp->find(R"("ok":false)"), std::string::npos);
        fake_usb.close();
    }

    // 3. Concurrent unauthenticated peer cap closes excess connections immediately.
    {
        asio::io_context stall_io;
        std::vector<asio::ip::tcp::socket> held;
        for (std::size_t i = 0; i < kMaxUnauthenticatedPeers; ++i) {
            asio::ip::tcp::socket s(stall_io);
            s.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), port));
            held.push_back(std::move(s));
        }
        // Allow acceptor to accept all kMaxUnauthenticatedPeers sockets.
        std::this_thread::sleep_for(std::chrono::milliseconds{60});
        asio::ip::tcp::socket overflow(stall_io);
        overflow.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), port));
        std::array<char, 64> tmp{};
        std::error_code read_ec;
        (void)overflow.read_some(asio::buffer(tmp), read_ec);
        EXPECT_TRUE(read_ec); // Server immediately closed excess unauthenticated socket.
        held.clear();
    }

    receiver->stop();
    work.reset();
    io.stop();
}

TEST(DirectReceiverTest, ExplicitPcDisconnectDrainsQueuedTlsControlAndStopsReceiver) {
    asio::io_context io;
    auto work = asio::make_work_guard(io);
    std::string err;

    auto id = DirectIdentity::create_ephemeral(err);
    ASSERT_TRUE(id.has_value()) << err;
    const std::string pc_fp = id->cert_sha256_hex();

    auto store = std::make_shared<PairingStore>(std::filesystem::path{}, id->pc_id(), "DiscPC", pc_fp, true);
    std::string token;
    (void)store->submit_pending_pairing(
        "disc-phone", "Disc Phone", "123-456", false, [&](ApprovalDecision, std::string t) {
            token = std::move(t);
        });
    ASSERT_FALSE(token.empty());

    auto receiver = std::make_shared<DirectReceiver>(
        io, "127.0.0.1", 0, std::move(*id), store, session::StreamOptions{}, nullptr, nullptr);
    ASSERT_TRUE(receiver->start(err)) << err;
    const std::uint16_t port = receiver->bound_port();
    std::jthread io_thread([&io](std::stop_token stop) {
        std::stop_callback on_stop(stop, [&io] { io.stop(); });
        io.run();
    });

    PinnedLoopbackClient client(port, pc_fp);
    ASSERT_TRUE(client.connect_and_handshake(err)) << err;
    const std::string auth_json =
        R"({"type":"auth_request","deviceId":"disc-phone","deviceToken":")" + token + R"(","transport":"wifi"})";
    ASSERT_TRUE(client.send_frame(protocol::encode_direct_control_json(auth_json), err));
    const auto auth_resp = client.read_control_json();
    ASSERT_TRUE(auth_resp.has_value());
    ASSERT_NE(auth_resp->find(R"("ok":true)"), std::string::npos);

    // Queue both writes in one handler, then stop exactly as the PC controls do.
    // No write completion can interleave on this single-threaded io_context.
    asio::post(io, [receiver] {
        receiver->request_keyframe();
        receiver->disconnect_active("PC disconnect requested");
        receiver->stop();
    });

    // Active session is released immediately, before the write drain completes.
    ASSERT_TRUE(wait_for([&]() { return !receiver->has_active_session(); }));
    // Explicit disconnect revokes session-only trust immediately (no reconnect grace).
    EXPECT_FALSE(store->authenticate_device("disc-phone", token).has_value());

    EXPECT_NE(client.read_control_json().value_or("").find("request_keyframe"), std::string::npos);
    EXPECT_NE(client.read_control_json().value_or("").find(R"("type":"disconnect")"), std::string::npos);
    // Socket closes after the final control drains.
    EXPECT_FALSE(client.read_control_json().has_value());

    client.close();
    EXPECT_FALSE(receiver->listening());
    EXPECT_FALSE(receiver->has_active_session());
    work.reset();
    io.stop();
}

} // namespace
} // namespace works::dreamteam::xiascreen::direct
