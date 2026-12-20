#include "net/http_ws_server.hpp"
#include "xiascreen/protocol/ws_wire.hpp"

#include <asio.hpp>
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace works::dreamteam::xiascreen::net {
namespace {

[[nodiscard]] std::string http_get(std::uint16_t port, std::string_view path) {
    asio::io_context client_io;
    asio::ip::tcp::socket sock(client_io);
    sock.connect(asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), port));

    const std::string req =
        "GET " + std::string(path) + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    asio::write(sock, asio::buffer(req));

    std::string response;
    std::array<char, 4096> buf{};
    std::error_code ec;
    while (true) {
        const std::size_t n = sock.read_some(asio::buffer(buf), ec);
        if (n > 0U) {
            response.append(buf.data(), n);
        }
        if (ec) {
            break;
        }
    }
    return response;
}

TEST(HttpWsServerTest, ServesEmbeddedWebClientObsHealthAndWebSocketBroadcast) {
    asio::io_context io;
    std::atomic<bool> got_client_msg{false};
    std::string received_text;

    auto server = std::make_shared<HttpWsServer>(
        io,
        "127.0.0.1",
        0,
        HttpWsCallbacks{
            .build_health_json = []() { return std::string(R"({"ok":true,"appId":"works.dreamteam.xiascreen"})"); },
            .on_client_text =
                [&](std::string_view text) {
                    received_text.assign(text);
                    got_client_msg.store(true);
                },
            .on_client_joined = {},
        });

    std::string err;
    ASSERT_TRUE(server->start(err)) << err;
    const std::uint16_t port = server->bound_port();
    ASSERT_NE(port, 0U);

    server->set_cached_status_json(R"({"type":"status","state":"idle"})");

    std::jthread io_thread([&]() { io.run(); });

    // 1. Verify embedded HTML on / and /obs
    const std::string root_resp = http_get(port, "/");
    EXPECT_NE(root_resp.find("200 OK"), std::string::npos);
    EXPECT_NE(root_resp.find("XiaScreen Listener"), std::string::npos);

    const std::string obs_resp = http_get(port, "/obs");
    EXPECT_NE(obs_resp.find("200 OK"), std::string::npos);
    EXPECT_NE(obs_resp.find("XiaScreen Listener"), std::string::npos);

    // 2. Verify /health JSON
    const std::string health_resp = http_get(port, "/health");
    EXPECT_NE(health_resp.find("200 OK"), std::string::npos);
    EXPECT_NE(health_resp.find("works.dreamteam.xiascreen"), std::string::npos);

    // 3. Verify RFC 6455 WebSocket upgrade, cached status replay, binary broadcast & masked client text
    {
        asio::io_context ws_io;
        asio::ip::tcp::socket ws_sock(ws_io);
        ws_sock.connect(asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), port));

        const std::string upgrade =
            "GET /ws HTTP/1.1\r\n"
            "Host: 127.0.0.1\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        asio::write(ws_sock, asio::buffer(upgrade));

        std::vector<std::byte> rx;
        std::array<std::byte, 4096> chunk{};
        std::size_t hdr_end = std::string::npos;
        while (hdr_end == std::string::npos) {
            const std::size_t n = ws_sock.read_some(asio::buffer(chunk));
            rx.insert(rx.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
            const std::string_view sv(reinterpret_cast<const char*>(rx.data()), rx.size());
            hdr_end = sv.find("\r\n\r\n");
        }
        const std::string hdr(reinterpret_cast<const char*>(rx.data()), hdr_end);
        EXPECT_NE(hdr.find("101 Switching Protocols"), std::string::npos);
        EXPECT_NE(hdr.find("s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), std::string::npos);

        rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(hdr_end + 4U));

        // Expect cached status text frame automatically replayed on join
        protocol::WsDecodeResult decoded;
        while (!decoded.frame.has_value()) {
            decoded = protocol::decode_ws_frame(rx);
            if (!decoded.frame.has_value()) {
                const std::size_t n = ws_sock.read_some(asio::buffer(chunk));
                rx.insert(rx.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
            }
        }
        ASSERT_FALSE(decoded.protocol_error);
        EXPECT_EQ(decoded.frame->opcode, protocol::WsOpcode::Text);
        rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(decoded.bytes_consumed));

        // Send a masked client text command -> server callback
        const std::string cmd = R"({"type":"back"})";
        const std::array<std::byte, 4> mask = {
            std::byte{0x12}, std::byte{0x34}, std::byte{0x56}, std::byte{0x78}};
        std::vector<std::byte> masked_frame;
        masked_frame.push_back(std::byte{0x81});
        masked_frame.push_back(static_cast<std::byte>(0x80U | cmd.size()));
        masked_frame.insert(masked_frame.end(), mask.begin(), mask.end());
        for (std::size_t i = 0; i < cmd.size(); ++i) {
            masked_frame.push_back(static_cast<std::byte>(cmd[i]) ^ mask[i & 3U]);
        }
        asio::write(ws_sock, asio::buffer(masked_frame));

        // Broadcast a binary media envelope from server -> client
        const std::array<std::byte, 3> media = {std::byte{0xAA}, std::byte{0xBB}, std::byte{0xCC}};
        const auto env = protocol::build_media_envelope(
            protocol::WsMediaType::Video, protocol::kWsFlagKeyFrame, 16667ULL, 1000ULL, media);
        server->broadcast_binary_envelope(env, false);

        protocol::WsDecodeResult bin_dec;
        while (!bin_dec.frame.has_value()) {
            bin_dec = protocol::decode_ws_frame(rx);
            if (!bin_dec.frame.has_value()) {
                const std::size_t n = ws_sock.read_some(asio::buffer(chunk));
                rx.insert(rx.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
            }
        }
        ASSERT_FALSE(bin_dec.protocol_error);
        EXPECT_EQ(bin_dec.frame->opcode, protocol::WsOpcode::Binary);
        EXPECT_EQ(bin_dec.frame->payload, env);

        for (int i = 0; i < 50 && !got_client_msg.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds{10});
        }
        EXPECT_TRUE(got_client_msg.load());
        EXPECT_EQ(received_text, cmd);
    }

    server->stop();
    io.stop();
}

} // namespace
} // namespace works::dreamteam::xiascreen::net
