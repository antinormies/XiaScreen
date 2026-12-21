#include "net/http_ws_server.hpp"
#include "net/status_http_server.hpp"
#include "session/scrcpy_session.hpp"
#include "status/companion_status.hpp"
#include "xiascreen/protocol/scrcpy_protocol.hpp"
#include "xiascreen/protocol/ws_wire.hpp"
#include "xiascreen/watchdog/session_watchdog.hpp"

#include <asio.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace works::dreamteam::xiascreen::net {
namespace {

struct HttpResponse {
    std::string status_line;
    std::string headers;
    std::string body;
};

[[nodiscard]] HttpResponse send_raw_http(
    std::uint16_t port,
    std::string_view raw_request,
    bool split_first_chunk = false) {
    asio::io_context client_io;
    asio::ip::tcp::socket sock(client_io);
    sock.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), port));

    if (split_first_chunk && raw_request.size() > 10U) {
        asio::write(sock, asio::buffer(raw_request.data(), 10U));
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
        asio::write(sock, asio::buffer(raw_request.data() + 10U, raw_request.size() - 10U));
    } else {
        asio::write(sock, asio::buffer(raw_request.data(), raw_request.size()));
    }

    std::string raw_resp;
    std::array<char, 4096> buf{};
    std::error_code ec;
    while (true) {
        const std::size_t n = sock.read_some(asio::buffer(buf), ec);
        if (n > 0U) {
            raw_resp.append(buf.data(), n);
        }
        if (ec) {
            break;
        }
    }

    HttpResponse parsed;
    const std::size_t line_end = raw_resp.find("\r\n");
    if (line_end != std::string::npos) {
        parsed.status_line = raw_resp.substr(0, line_end);
    }
    const std::size_t hdr_end = raw_resp.find("\r\n\r\n");
    if (hdr_end != std::string::npos) {
        parsed.headers = raw_resp.substr(0, hdr_end);
        parsed.body = raw_resp.substr(hdr_end + 4U);
    } else {
        parsed.body = raw_resp;
    }
    return parsed;
}

[[nodiscard]] HttpResponse http_request(
    std::uint16_t port,
    std::string_view method,
    std::string_view target,
    std::string_view extra_headers = {},
    bool split_first_chunk = false) {
    std::string req;
    req.append(method);
    req.push_back(' ');
    req.append(target);
    req.append(" HTTP/1.1\r\nHost: 127.0.0.1\r\n");
    req.append(extra_headers);
    req.append("Connection: close\r\n\r\n");
    return send_raw_http(port, req, split_first_chunk);
}

[[nodiscard]] std::vector<std::byte> make_device_meta_bytes(std::string_view device_name) {
    std::vector<std::byte> bytes(protocol::kDeviceMetaLength, std::byte{0});
    const std::size_t copy_len = std::min(device_name.size(), protocol::kDeviceMetaLength - 1U);
    if (copy_len > 0U) {
        std::memcpy(bytes.data(), device_name.data(), copy_len);
    }
    return bytes;
}

[[nodiscard]] std::vector<std::byte> make_codec_header_bytes(protocol::CodecId codec) {
    std::vector<std::byte> bytes(protocol::kCodecHeaderLength, std::byte{0});
    protocol::write_be32(
        std::span<std::byte, 4>{bytes.data(), 4},
        static_cast<std::uint32_t>(codec));
    return bytes;
}

[[nodiscard]] std::vector<std::byte> make_session_meta_bytes(std::uint32_t width, std::uint32_t height) {
    std::vector<std::byte> bytes(protocol::kPacketHeaderLength, std::byte{0});
    protocol::write_be32(std::span<std::byte, 4>{bytes.data() + 0, 4}, 0x80000000U);
    protocol::write_be32(std::span<std::byte, 4>{bytes.data() + 4, 4}, width);
    protocol::write_be32(std::span<std::byte, 4>{bytes.data() + 8, 4}, height);
    return bytes;
}

[[nodiscard]] std::vector<std::byte> make_media_packet_bytes(
    bool is_config,
    bool is_keyframe,
    std::uint64_t pts_us,
    std::size_t payload_size) {
    std::uint64_t pts_and_flags = is_config ? protocol::kPacketFlagConfig : (pts_us & protocol::kPacketPtsMask);
    if (!is_config && is_keyframe) {
        pts_and_flags |= protocol::kPacketFlagKeyFrame;
    }
    std::vector<std::byte> bytes(protocol::kPacketHeaderLength + payload_size, std::byte{0x42});
    protocol::write_be64(std::span<std::byte, 8>{bytes.data() + 0, 8}, pts_and_flags);
    protocol::write_be32(
        std::span<std::byte, 4>{bytes.data() + 8, 4},
        static_cast<std::uint32_t>(payload_size));
    return bytes;
}

[[nodiscard]] bool wait_until(
    const std::function<bool()>& predicate,
    std::chrono::milliseconds timeout = std::chrono::milliseconds{2000}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return predicate();
}

TEST(StatusHttpServerTest, QualityRequiresOneCurrentSessionAndAnExplicitPairOfSettings) {
    asio::io_context io;
    std::atomic<int> applied{0};
    auto server = std::make_shared<StatusHttpServer>(
        io, [] { return "{}"; }, 0U, std::chrono::milliseconds{2000}, StatusHttpServer::DisconnectHandler{},
        [&applied](std::string_view id, session::StreamChoice choice) -> StatusHttpServer::QualityResult {
            using Outcome = StatusHttpServer::QualityOutcome;
            if (id != "abc") return {Outcome::Conflict, {}};
            if (choice != session::StreamChoice{"native", 90}) return {Outcome::Unsupported, {}};
            return {Outcome::Accepted, [&applied](bool written) { if (written) ++applied; }};
        });
    std::string error;
    ASSERT_TRUE(server->start(error));
    std::jthread worker([&io]() { io.run(); });
    const auto port = server->bound_port();
    const std::string settings = "X-XiaScreen-Quality: native\r\nX-XiaScreen-Fps: 90\r\n";
    const std::string session = "X-XiaScreen-Session: abc\r\n";
    const auto valid = settings + session;
    const auto post = [port](const std::string& headers) {
        return http_request(port, "POST", "/quality", headers, true).status_line;
    };
    EXPECT_TRUE(post(valid).starts_with("HTTP/1.1 202"));
    EXPECT_TRUE(post(settings).starts_with("HTTP/1.1 400"));
    EXPECT_TRUE(post(session).starts_with("HTTP/1.1 400"));
    EXPECT_TRUE(post(valid + settings).starts_with("HTTP/1.1 400"));
    EXPECT_TRUE(post(valid + "Origin: http://localhost\r\n").starts_with("HTTP/1.1 403"));
    EXPECT_TRUE(post(valid + "Content-Length: 10\r\n").starts_with("HTTP/1.1 400"));
    EXPECT_TRUE(post(settings + "X-XiaScreen-Session: stale\r\n").starts_with("HTTP/1.1 409"));
    EXPECT_TRUE(post(session + "X-XiaScreen-Quality: 720\r\nX-XiaScreen-Fps: 480\r\n").starts_with("HTTP/1.1 422"));
    EXPECT_EQ(applied.load(), 1);
    server->stop();
    io.stop();
}

TEST(StatusHttpServerTest, ServesReadOnlyGetStatusIsolatedFromCustomViewerPort) {
    asio::io_context io;

    // Bind viewer server to a separate custom port (0 -> OS ephemeral) and verify status server gets
    // its own distinct ephemeral loopback-only port.
    auto viewer_server = std::make_shared<HttpWsServer>(
        io,
        "127.0.0.1",
        0,
        HttpWsCallbacks{
            .build_health_json = []() { return std::string(R"({"ok":true,"serial":"DO_NOT_LEAK"})"); },
            .on_client_text = {},
            .on_client_joined = {},
        });
    std::string err;
    ASSERT_TRUE(viewer_server->start(err)) << err;

    auto status_server = std::make_shared<StatusHttpServer>(
        io,
        []() {
            status::CompanionStatusSnapshot snap;
            snap.session_id = "00000001abcdef0123456789";
            snap.state = watchdog::SessionState::Connecting;
            snap.transport = "usb";
            snap.video_codec = "h264";
            snap.audio_codec = "disabled";
            return status::serialize_companion_status_json(snap);
        },
        0U);
    ASSERT_TRUE(status_server->start(err)) << err;

    const std::uint16_t viewer_port = viewer_server->bound_port();
    const std::uint16_t status_port = status_server->bound_port();
    ASSERT_NE(viewer_port, 0U);
    ASSERT_NE(status_port, 0U);
    EXPECT_NE(viewer_port, status_port);
    EXPECT_EQ(status_server->bound_address(), "127.0.0.1");

    std::jthread io_thread([&]() { io.run(); });

    // Valid GET /status (including fragmented TCP header delivery)
    const auto ok_resp = http_request(status_port, "GET", "/status", {}, true);
    EXPECT_EQ(ok_resp.status_line, "HTTP/1.1 200 OK");
    EXPECT_NE(ok_resp.headers.find("Content-Type: application/json; charset=utf-8"), std::string::npos);
    EXPECT_NE(ok_resp.headers.find("Cache-Control: no-store"), std::string::npos);
    EXPECT_NE(ok_resp.headers.find("Connection: close"), std::string::npos);
    EXPECT_NE(ok_resp.body.find(R"("appId":"works.dreamteam.xiascreen")"), std::string::npos);
    EXPECT_NE(ok_resp.body.find(R"("sessionId":"00000001abcdef0123456789")"), std::string::npos);
    EXPECT_NE(ok_resp.body.find(R"("state":"connecting")"), std::string::npos);
    EXPECT_NE(ok_resp.body.find(R"("audioCodec":"disabled")"), std::string::npos);
    EXPECT_EQ(ok_resp.body.find("DO_NOT_LEAK"), std::string::npos);

    // Existing viewer routes remain completely intact on the viewer port.
    const auto viewer_root = http_request(viewer_port, "GET", "/");
    EXPECT_EQ(viewer_root.status_line, "HTTP/1.1 200 OK");
    EXPECT_NE(viewer_root.body.find("XiaScreen Listener"), std::string::npos);

    const auto viewer_health = http_request(viewer_port, "GET", "/health");
    EXPECT_EQ(viewer_health.status_line, "HTTP/1.1 200 OK");
    EXPECT_NE(viewer_health.body.find("DO_NOT_LEAK"), std::string::npos);

    status_server->stop();
    viewer_server->stop();
    io.stop();
}

TEST(StatusHttpServerTest, EnforcesStrictIsolationRejectingOtherRoutesMethodsUpgradesAndAbuse) {
    asio::io_context io;
    auto status_server = std::make_shared<StatusHttpServer>(
        io,
        []() { return status::serialize_companion_status_json(status::CompanionStatusSnapshot{}); },
        0U,
        std::chrono::milliseconds{150});

    std::string err;
    ASSERT_TRUE(status_server->start(err)) << err;
    const std::uint16_t port = status_server->bound_port();
    std::jthread io_thread([&]() { io.run(); });

    // Non-/status routes are strictly 404 (never expose viewer, OBS, health, or WebSocket).
    for (const std::string_view route : {"/", "/index.html", "/obs", "/health", "/ws", "/status/", "/status?cmd=reset"}) {
        const auto resp = http_request(port, "GET", route);
        EXPECT_EQ(resp.status_line, "HTTP/1.1 404 Not Found") << "route=" << route;
        EXPECT_EQ(resp.body.find("XiaScreen Listener"), std::string::npos);
    }

    // WebSocket upgrade attempts on /ws and /status must NEVER upgrade (no 101).
    const std::string ws_headers =
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n";

    const auto ws_route_resp = http_request(port, "GET", "/ws", ws_headers);
    EXPECT_EQ(ws_route_resp.status_line, "HTTP/1.1 404 Not Found");
    EXPECT_EQ(ws_route_resp.status_line.find("101"), std::string::npos);

    const auto ws_status_resp = http_request(port, "GET", "/status", ws_headers);
    EXPECT_EQ(ws_status_resp.status_line, "HTTP/1.1 400 Bad Request");
    EXPECT_EQ(ws_status_resp.status_line.find("101"), std::string::npos);

    // Non-GET methods on /status are rejected with 405 and Allow: GET.
    for (const std::string_view method : {"POST", "PUT", "DELETE", "PATCH", "HEAD", "OPTIONS"}) {
        const auto resp = http_request(port, method, "/status");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 405 Method Not Allowed") << "method=" << method;
        EXPECT_NE(resp.headers.find("Allow: GET"), std::string::npos);
    }

    // Malformed HTTP request line -> 400.
    const auto bad_req = send_raw_http(port, "BROKEN_LINE\r\n\r\n");
    EXPECT_EQ(bad_req.status_line, "HTTP/1.1 400 Bad Request");

    // Oversized HTTP headers (> 8 KiB) -> 431.
    const std::string huge_header = "X-Pad: " + std::string(9000U, 'a') + "\r\n";
    const auto huge_resp = http_request(port, "GET", "/status", huge_header);
    EXPECT_EQ(huge_resp.status_line, "HTTP/1.1 431 Request Header Fields Too Large");

    // Stalled connection must not block healthy polls and must be reaped after request timeout.
    asio::io_context stall_io;
    asio::ip::tcp::socket stalled_sock(stall_io);
    stalled_sock.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), port));
    asio::write(stalled_sock, asio::buffer(std::string_view("GET /sta")));

    const auto healthy_resp = http_request(port, "GET", "/status");
    EXPECT_EQ(healthy_resp.status_line, "HTTP/1.1 200 OK");

    EXPECT_TRUE(wait_until([&]() { return status_server->active_connection_count() == 0U; }));

    std::error_code close_ec;
    stalled_sock.close(close_ec);
    status_server->stop();
    io.stop();
}

TEST(StatusHttpServerTest, TracksScrcpySessionStateChangesWithoutStreamingBeforeFramesAndDistinguishesDisabledAudio) {
    asio::io_context io;
    auto work_guard = asio::make_work_guard(io);

    auto viewer_server = std::make_shared<HttpWsServer>(
        io,
        "127.0.0.1",
        0,
        HttpWsCallbacks{});
    std::string err;
    ASSERT_TRUE(viewer_server->start(err)) << err;

    std::mutex state_mutex;
    watchdog::SessionWatchdog watchdog;
    std::shared_ptr<session::ScrcpySession> active_session;
    std::string active_session_id;

    auto status_server = std::make_shared<StatusHttpServer>(
        io,
        [&]() {
            std::lock_guard<std::mutex> lock(state_mutex);
            std::optional<session::SessionMetrics> metrics;
            if (active_session) {
                metrics = active_session->metrics();
            }
            const auto snap = status::build_companion_status_snapshot(
                watchdog.state(),
                watchdog.active_serial(),
                active_session_id,
                metrics,
                viewer_server->client_count());
            return status::serialize_companion_status_json(snap);
        },
        0U);
    ASSERT_TRUE(status_server->start(err)) << err;

    const std::uint16_t viewer_port = viewer_server->bound_port();
    const std::uint16_t status_port = status_server->bound_port();
    std::jthread io_thread([&]() { io.run(); });

    // 1. Idle state before any device attaches.
    {
        const auto resp = http_request(status_port, "GET", "/status");
        ASSERT_EQ(resp.status_line, "HTTP/1.1 200 OK");
        EXPECT_NE(resp.body.find(R"("state":"idle")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("sessionId":"")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("transport":"")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("clients":0)"), std::string::npos);
    }

    // Connect a viewer WebSocket client on the separate viewer port to verify client counting & playback path.
    asio::io_context ws_io;
    asio::ip::tcp::socket ws_sock(ws_io);
    ws_sock.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), viewer_port));
    const std::string ws_upgrade =
        "GET /ws HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
    asio::write(ws_sock, asio::buffer(ws_upgrade));
    std::array<char, 1024> ws_hdr_buf{};
    const std::size_t ws_hdr_n = ws_sock.read_some(asio::buffer(ws_hdr_buf));
    ASSERT_NE(std::string_view(ws_hdr_buf.data(), ws_hdr_n).find("101 Switching Protocols"), std::string_view::npos);
    ASSERT_TRUE(wait_until([&]() { return viewer_server->client_count() == 1U; }));

    // 2. Start Session 1 (USB, audio enabled) and drive wire bytes step-by-step.
    std::string session1_id;
    std::uint16_t scrcpy_port = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        ASSERT_EQ(
            watchdog.on_device_attached("SENSITIVE_USB_SERIAL", std::chrono::steady_clock::now()),
            watchdog::WatchdogAction::StartSession);
        session1_id = status::generate_opaque_session_id();
        active_session_id = session1_id;

        session::ScrcpyLaunchConfig cfg;
        cfg.enable_audio = true;
        cfg.enable_control = true;

        active_session = std::make_shared<session::ScrcpySession>(
            io,
            std::filesystem::path{},
            std::filesystem::path{},
            "SENSITIVE_USB_SERIAL",
            cfg,
            viewer_server,
            session::SessionCallbacks{
                .on_ready =
                    [&, sid = session1_id](std::string_view) {
                        std::lock_guard<std::mutex> cb_lock(state_mutex);
                        if (active_session_id == sid) {
                            watchdog.on_stream_started(std::chrono::steady_clock::now());
                        }
                    },
                .on_metadata_updated = {},
                .on_frame_activity =
                    [&, sid = session1_id]() {
                        std::lock_guard<std::mutex> cb_lock(state_mutex);
                        if (active_session_id == sid) {
                            watchdog.on_frame_received(std::chrono::steady_clock::now());
                        }
                    },
                .on_ended =
                    [&, sid = session1_id](std::string_view) {
                        std::lock_guard<std::mutex> cb_lock(state_mutex);
                        if (active_session_id == sid) {
                            (void)watchdog.on_stream_error(std::chrono::steady_clock::now());
                            active_session_id.clear();
                            active_session.reset();
                        }
                    },
            });
        ASSERT_TRUE(active_session->start_loopback_listener(scrcpy_port, err)) << err;
    }

    asio::io_context mock_io;
    asio::ip::tcp::socket video_sock(mock_io);
    asio::ip::tcp::socket audio_sock(mock_io);
    asio::ip::tcp::socket control_sock(mock_io);
    const asio::ip::tcp::endpoint scrcpy_ep(asio::ip::address_v4::loopback(), scrcpy_port);
    video_sock.connect(scrcpy_ep);
    audio_sock.connect(scrcpy_ep);
    control_sock.connect(scrcpy_ep);

    // Send device_meta + H264 codec header + 1920x1080 geometry + SPS/PPS config packet (NO video frame yet!).
    const auto dev_meta = make_device_meta_bytes("Private Phone Name");
    const auto h264_hdr = make_codec_header_bytes(protocol::CodecId::H264);
    const auto geo_hdr = make_session_meta_bytes(1920U, 1080U);
    const auto vcfg_pkt = make_media_packet_bytes(true, false, 0ULL, 24U);
    asio::write(video_sock, asio::buffer(dev_meta));
    asio::write(video_sock, asio::buffer(h264_hdr));
    asio::write(video_sock, asio::buffer(geo_hdr));
    asio::write(video_sock, asio::buffer(vcfg_pkt));

    // Also send Opus header + 1 audio packet BEFORE any video frame arrives.
    const auto opus_hdr = make_codec_header_bytes(protocol::CodecId::Opus);
    const auto audio_pkt = make_media_packet_bytes(false, false, 20000ULL, 120U);
    asio::write(audio_sock, asio::buffer(opus_hdr));
    asio::write(audio_sock, asio::buffer(audio_pkt));

    ASSERT_TRUE(wait_until([&]() {
        const auto resp = http_request(status_port, "GET", "/status");
        return resp.body.find(R"("width":1920)") != std::string::npos &&
               resp.body.find(R"("audioPackets":1)") != std::string::npos;
    }));

    // Must STILL be "connecting" because zero non-config video frames have arrived!
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_NE(resp.body.find(R"("state":"connecting")"), std::string::npos) << resp.body;
        EXPECT_NE(resp.body.find(R"("sessionId":")" + session1_id + "\""), std::string::npos);
        EXPECT_NE(resp.body.find(R"("transport":"usb")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("width":1920,"height":1080)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("videoFrames":0)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("audioPackets":1)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("clients":1)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("videoCodec":"h264")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("audioCodec":"opus")"), std::string::npos);
        EXPECT_EQ(resp.body.find("SENSITIVE_USB_SERIAL"), std::string::npos);
        EXPECT_EQ(resp.body.find("Private Phone Name"), std::string::npos);
    }

    // Now send the first real video keyframe -> transitions to "streaming"!
    const auto keyframe_pkt = make_media_packet_bytes(false, true, 16667ULL, 400U);
    asio::write(video_sock, asio::buffer(keyframe_pkt));

    ASSERT_TRUE(wait_until([&]() {
        const auto resp = http_request(status_port, "GET", "/status");
        return resp.body.find(R"("state":"streaming")") != std::string::npos;
    }));
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_NE(resp.body.find(R"("sessionId":")" + session1_id + "\""), std::string::npos);
        EXPECT_NE(resp.body.find(R"("videoFrames":1)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("videoBytes":424)"), std::string::npos);
    }

    // Verify the viewer WebSocket still receives the live binary video keyframe intact.
    {
        std::vector<std::byte> ws_rx;
        std::array<std::byte, 4096> chunk{};
        bool saw_video_keyframe = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
        while (!saw_video_keyframe && std::chrono::steady_clock::now() < deadline) {
            const std::size_t n = ws_sock.read_some(asio::buffer(chunk));
            ws_rx.insert(ws_rx.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
            while (!ws_rx.empty()) {
                const auto dec = protocol::decode_ws_frame(ws_rx);
                ASSERT_FALSE(dec.protocol_error);
                if (!dec.frame.has_value()) {
                    break;
                }
                if (dec.frame->opcode == protocol::WsOpcode::Binary &&
                    dec.frame->payload.size() == protocol::kWsMediaEnvelopeHeaderBytes + 400U &&
                    dec.frame->payload[0] == static_cast<std::byte>(protocol::WsMediaType::Video) &&
                    (std::to_integer<std::uint8_t>(dec.frame->payload[1]) & protocol::kWsFlagKeyFrame) != 0U) {
                    saw_video_keyframe = true;
                }
                ws_rx.erase(ws_rx.begin(), ws_rx.begin() + static_cast<std::ptrdiff_t>(dec.bytes_consumed));
            }
        }
        EXPECT_TRUE(saw_video_keyframe);
    }

    // Verify concurrent /status polls succeed cleanly while streaming.
    {
        std::vector<std::jthread> pollers;
        std::atomic<int> ok_count{0};
        for (int i = 0; i < 8; ++i) {
            pollers.emplace_back([&, status_port]() {
                const auto resp = http_request(status_port, "GET", "/status");
                if (resp.status_line == "HTTP/1.1 200 OK" &&
                    resp.body.find(R"("state":"streaming")") != std::string::npos) {
                    ok_count.fetch_add(1);
                }
            });
        }
        pollers.clear();
        EXPECT_EQ(ok_count.load(), 8);
    }

    // Close video socket -> enters "reconnecting", clears sessionId & counters.
    video_sock.close();
    audio_sock.close();
    control_sock.close();

    ASSERT_TRUE(wait_until([&]() {
        const auto resp = http_request(status_port, "GET", "/status");
        return resp.body.find(R"("state":"reconnecting")") != std::string::npos;
    }));
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_NE(resp.body.find(R"("sessionId":"")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("transport":"usb")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("videoFrames":0)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("width":0,"height":0)"), std::string::npos);
    }

    // 3. Start Session 2 with --no-audio (enable_audio=false) and H.265 -> new sessionId & audioCodec="disabled".
    std::string session2_id;
    std::uint16_t scrcpy_port_2 = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        ASSERT_EQ(
            watchdog.tick(std::chrono::steady_clock::now() + std::chrono::seconds{1}),
            watchdog::WatchdogAction::RestartSession);
        session2_id = status::generate_opaque_session_id();
        EXPECT_NE(session2_id, session1_id);
        active_session_id = session2_id;

        session::ScrcpyLaunchConfig cfg;
        cfg.video_codec = "h265";
        cfg.enable_audio = false;
        cfg.enable_control = false;

        active_session = std::make_shared<session::ScrcpySession>(
            io,
            std::filesystem::path{},
            std::filesystem::path{},
            "SENSITIVE_USB_SERIAL",
            cfg,
            viewer_server,
            session::SessionCallbacks{
                .on_ready =
                    [&, sid = session2_id](std::string_view) {
                        std::lock_guard<std::mutex> cb_lock(state_mutex);
                        if (active_session_id == sid) {
                            watchdog.on_stream_started(std::chrono::steady_clock::now());
                        }
                    },
                .on_metadata_updated = {},
                .on_frame_activity = {},
                .on_ended = {},
            });
        ASSERT_TRUE(active_session->start_loopback_listener(scrcpy_port_2, err)) << err;
    }

    // Even before any socket connects, --no-audio immediately distinguishes audioCodec="disabled".
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_NE(resp.body.find(R"("state":"connecting")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("sessionId":")" + session2_id + "\""), std::string::npos);
        EXPECT_NE(resp.body.find(R"("audioCodec":"disabled")"), std::string::npos);
    }

    asio::ip::tcp::socket video_sock_2(mock_io);
    video_sock_2.connect(asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), scrcpy_port_2));
    asio::write(video_sock_2, asio::buffer(make_device_meta_bytes("Device2")));
    asio::write(video_sock_2, asio::buffer(make_codec_header_bytes(protocol::CodecId::H265)));
    asio::write(video_sock_2, asio::buffer(make_session_meta_bytes(1280U, 720U)));
    asio::write(video_sock_2, asio::buffer(make_media_packet_bytes(false, true, 33333ULL, 256U)));

    ASSERT_TRUE(wait_until([&]() {
        const auto resp = http_request(status_port, "GET", "/status");
        return resp.body.find(R"("state":"streaming")") != std::string::npos &&
               resp.body.find(R"("videoCodec":"h265")") != std::string::npos;
    }));
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_NE(resp.body.find(R"("audioCodec":"disabled")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("audioPackets":0,"audioBytes":0)"), std::string::npos);
    }
    video_sock_2.close();

    // 4. Start Session 3 with audio enabled, where device reports CodecId::ConfigError on audio socket ->
    // audioCodec becomes "disabled" while video streams normally.
    std::string session3_id;
    std::uint16_t scrcpy_port_3 = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (active_session) {
            active_session->stop();
            active_session.reset();
        }
        (void)watchdog.on_device_detached("SENSITIVE_USB_SERIAL", std::chrono::steady_clock::now());
        ASSERT_EQ(
            watchdog.on_device_attached("192.168.1.99:5555", std::chrono::steady_clock::now()),
            watchdog::WatchdogAction::StartSession);
        session3_id = status::generate_opaque_session_id();
        EXPECT_NE(session3_id, session2_id);
        active_session_id = session3_id;

        session::ScrcpyLaunchConfig cfg;
        cfg.enable_audio = true;
        cfg.enable_control = false;

        active_session = std::make_shared<session::ScrcpySession>(
            io,
            std::filesystem::path{},
            std::filesystem::path{},
            "192.168.1.99:5555",
            cfg,
            viewer_server,
            session::SessionCallbacks{
                .on_ready =
                    [&, sid = session3_id](std::string_view) {
                        std::lock_guard<std::mutex> cb_lock(state_mutex);
                        if (active_session_id == sid) {
                            watchdog.on_stream_started(std::chrono::steady_clock::now());
                        }
                    },
                .on_metadata_updated = {},
                .on_frame_activity = {},
                .on_ended = {},
            });
        ASSERT_TRUE(active_session->start_loopback_listener(scrcpy_port_3, err)) << err;
    }

    asio::ip::tcp::socket video_sock_3(mock_io);
    asio::ip::tcp::socket audio_sock_3(mock_io);
    const asio::ip::tcp::endpoint scrcpy_ep_3(asio::ip::address_v4::loopback(), scrcpy_port_3);
    video_sock_3.connect(scrcpy_ep_3);
    audio_sock_3.connect(scrcpy_ep_3);

    asio::write(audio_sock_3, asio::buffer(make_codec_header_bytes(protocol::CodecId::ConfigError)));
    asio::write(video_sock_3, asio::buffer(make_device_meta_bytes("WifiPhone")));
    asio::write(video_sock_3, asio::buffer(make_codec_header_bytes(protocol::CodecId::H264)));
    asio::write(video_sock_3, asio::buffer(make_session_meta_bytes(1920U, 1080U)));
    asio::write(video_sock_3, asio::buffer(make_media_packet_bytes(false, true, 50000ULL, 300U)));

    ASSERT_TRUE(wait_until([&]() {
        const auto resp = http_request(status_port, "GET", "/status");
        return resp.body.find(R"("state":"streaming")") != std::string::npos &&
               resp.body.find(R"("audioCodec":"disabled")") != std::string::npos;
    }));
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_NE(resp.body.find(R"("transport":"wifi")"), std::string::npos);
        EXPECT_EQ(resp.body.find("192.168.1.99"), std::string::npos);
        EXPECT_EQ(resp.body.find("WifiPhone"), std::string::npos);
    }

    video_sock_3.close();
    audio_sock_3.close();

    // 5. Start Session 4 with audio enabled where scrcpy sends CodecId::Disabled (0x00000000) ->
    // audioCodec becomes "disabled" while video streams normally.
    std::string session4_id;
    std::uint16_t scrcpy_port_4 = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (active_session) {
            active_session->stop();
            active_session.reset();
        }
        (void)watchdog.on_device_detached("192.168.1.99:5555", std::chrono::steady_clock::now());
        ASSERT_EQ(
            watchdog.on_device_attached("USB_AUDIO_DISABLED", std::chrono::steady_clock::now()),
            watchdog::WatchdogAction::StartSession);
        session4_id = status::generate_opaque_session_id();
        EXPECT_NE(session4_id, session3_id);
        active_session_id = session4_id;

        session::ScrcpyLaunchConfig cfg;
        cfg.enable_audio = true;
        cfg.enable_control = false;

        active_session = std::make_shared<session::ScrcpySession>(
            io,
            std::filesystem::path{},
            std::filesystem::path{},
            "USB_AUDIO_DISABLED",
            cfg,
            viewer_server,
            session::SessionCallbacks{
                .on_ready =
                    [&, sid = session4_id](std::string_view) {
                        std::lock_guard<std::mutex> cb_lock(state_mutex);
                        if (active_session_id == sid) {
                            watchdog.on_stream_started(std::chrono::steady_clock::now());
                        }
                    },
                .on_metadata_updated = {},
                .on_frame_activity = {},
                .on_ended = {},
            });
        ASSERT_TRUE(active_session->start_loopback_listener(scrcpy_port_4, err)) << err;
    }

    asio::ip::tcp::socket video_sock_4(mock_io);
    asio::ip::tcp::socket audio_sock_4(mock_io);
    const asio::ip::tcp::endpoint scrcpy_ep_4(asio::ip::address_v4::loopback(), scrcpy_port_4);
    video_sock_4.connect(scrcpy_ep_4);
    audio_sock_4.connect(scrcpy_ep_4);

    asio::write(audio_sock_4, asio::buffer(make_codec_header_bytes(protocol::CodecId::Disabled)));
    asio::write(video_sock_4, asio::buffer(make_device_meta_bytes("AudioOffPhone")));
    asio::write(video_sock_4, asio::buffer(make_codec_header_bytes(protocol::CodecId::H264)));
    asio::write(video_sock_4, asio::buffer(make_session_meta_bytes(1920U, 1080U)));
    asio::write(video_sock_4, asio::buffer(make_media_packet_bytes(false, true, 66666ULL, 300U)));

    ASSERT_TRUE(wait_until([&]() {
        const auto resp = http_request(status_port, "GET", "/status");
        return resp.body.find(R"("state":"streaming")") != std::string::npos &&
               resp.body.find(R"("audioCodec":"disabled")") != std::string::npos;
    }));
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_NE(resp.body.find(R"("sessionId":")" + session4_id + "\""), std::string::npos);
        EXPECT_NE(resp.body.find(R"("transport":"usb")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("audioPackets":0,"audioBytes":0)"), std::string::npos);
    }

    video_sock_4.close();
    audio_sock_4.close();

    // 6. Detach device -> returns cleanly to idle with cleared sessionId, transport, and counters.
    {
        std::lock_guard<std::mutex> lock(state_mutex);
        if (active_session) {
            active_session->stop();
            active_session.reset();
        }
        active_session_id.clear();
        ASSERT_EQ(
            watchdog.on_device_detached("USB_AUDIO_DISABLED", std::chrono::steady_clock::now()),
            watchdog::WatchdogAction::StopSession);
    }

    {
        const auto resp = http_request(status_port, "GET", "/status");
        ASSERT_EQ(resp.status_line, "HTTP/1.1 200 OK");
        EXPECT_NE(resp.body.find(R"("state":"idle")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("sessionId":"")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("transport":"")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("width":0,"height":0)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("videoFrames":0,"videoBytes":0)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("videoCodec":"","audioCodec":"")"), std::string::npos);
    }

    ws_sock.close();
    status_server->stop();
    viewer_server->stop();
    work_guard.reset();
    io.stop();
}

TEST(StatusHttpServerTest, DisconnectEnforcesHeaderOriginMethodBodyAndSessionValidation) {
    asio::io_context io;
    std::mutex state_mutex;
    std::string active_session_id = "00000001deadbeef01234567";
    bool session_active = true;
    std::atomic<int> disconnect_calls{0};
    std::atomic<bool> after_response_ran{false};
    std::atomic<bool> response_received_before_after_hook{false};

    auto viewer_server = std::make_shared<HttpWsServer>(io, "127.0.0.1", 0, HttpWsCallbacks{});
    std::string err;
    ASSERT_TRUE(viewer_server->start(err)) << err;

    auto status_server = std::make_shared<StatusHttpServer>(
        io,
        [&]() {
            std::lock_guard<std::mutex> lock(state_mutex);
            status::CompanionStatusSnapshot snap;
            if (session_active) {
                snap.state = watchdog::SessionState::Streaming;
                snap.session_id = active_session_id;
                snap.transport = "usb";
                snap.video_frames = 10;
            }
            return status::serialize_companion_status_json(snap);
        },
        0U,
        std::chrono::milliseconds{500},
        [&](std::string_view req_session_id) -> StatusHttpServer::DisconnectResult {
            disconnect_calls.fetch_add(1);
            std::lock_guard<std::mutex> lock(state_mutex);
            if (!session_active || active_session_id.empty()) {
                return {.outcome = StatusHttpServer::DisconnectOutcome::NoActiveSession, .after_response = {}};
            }
            if (req_session_id != active_session_id) {
                return {.outcome = StatusHttpServer::DisconnectOutcome::SessionMismatch, .after_response = {}};
            }
            session_active = false;
            active_session_id.clear();
            return {
                .outcome = StatusHttpServer::DisconnectOutcome::Disconnected,
                .after_response =
                    [&]() {
                        // Runs after async_write completes and socket is closed.
                        after_response_ran.store(true);
                    },
            };
        });
    ASSERT_TRUE(status_server->start(err)) << err;

    const std::uint16_t viewer_port = viewer_server->bound_port();
    const std::uint16_t status_port = status_server->bound_port();
    std::jthread io_thread([&]() { io.run(); });

    // Viewer HTTP server must NEVER expose /disconnect.
    {
        const auto resp = http_request(
            viewer_port,
            "POST",
            "/disconnect",
            "X-XiaScreen-Session: 00000001deadbeef01234567\r\nContent-Length: 0\r\n");
        EXPECT_NE(resp.status_line, "HTTP/1.1 200 OK");
        EXPECT_EQ(disconnect_calls.load(), 0);
    }

    // Wrong methods on /disconnect -> 405 with Allow: POST, no CORS headers, no redirects.
    for (const std::string_view method : {"GET", "OPTIONS", "PUT", "DELETE", "PATCH", "HEAD"}) {
        const auto resp = http_request(status_port, method, "/disconnect");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 405 Method Not Allowed") << "method=" << method;
        EXPECT_NE(resp.headers.find("Allow: POST"), std::string::npos);
        EXPECT_EQ(resp.headers.find("Access-Control-"), std::string::npos);
        EXPECT_EQ(resp.headers.find("Location:"), std::string::npos);
    }

    // Missing session header -> 400.
    {
        const auto resp = http_request(status_port, "POST", "/disconnect", "Content-Length: 0\r\n");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 400 Bad Request");
        EXPECT_EQ(disconnect_calls.load(), 0);
    }

    // Empty session header -> 400.
    {
        const auto resp = http_request(
            status_port,
            "POST",
            "/disconnect",
            "X-XiaScreen-Session:   \r\nContent-Length: 0\r\n");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 400 Bad Request");
        EXPECT_EQ(disconnect_calls.load(), 0);
    }

    // Duplicate session header -> 400.
    {
        const auto resp = http_request(
            status_port,
            "POST",
            "/disconnect",
            "X-XiaScreen-Session: 00000001deadbeef01234567\r\n"
            "X-XiaScreen-Session: 00000001deadbeef01234567\r\n"
            "Content-Length: 0\r\n");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 400 Bad Request");
        EXPECT_EQ(disconnect_calls.load(), 0);
    }

    // Browser-originated headers -> 403 Forbidden, no CORS headers.
    for (const std::string_view bad_hdr : {
             "Origin: http://127.0.0.1:8765\r\n",
             "Referer: http://example.com/\r\n",
             "Sec-Fetch-Site: cross-site\r\n",
             "Sec-Fetch-Mode: cors\r\n",
         }) {
        const std::string hdrs = std::string(bad_hdr) +
                                 "X-XiaScreen-Session: 00000001deadbeef01234567\r\nContent-Length: 0\r\n";
        const auto resp = http_request(status_port, "POST", "/disconnect", hdrs);
        EXPECT_EQ(resp.status_line, "HTTP/1.1 403 Forbidden") << "hdr=" << bad_hdr;
        EXPECT_EQ(resp.headers.find("Access-Control-"), std::string::npos);
        EXPECT_EQ(disconnect_calls.load(), 0);
    }

    // Non-empty body / Transfer-Encoding -> 400 (no arbitrary controls or serials accepted).
    {
        const auto resp = send_raw_http(
            status_port,
            "POST /disconnect HTTP/1.1\r\n"
            "Host: 127.0.0.1\r\n"
            "X-XiaScreen-Session: 00000001deadbeef01234567\r\n"
            "Content-Length: 15\r\n"
            "Connection: close\r\n\r\n"
            R"({"serial":"x"})");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 400 Bad Request");
        EXPECT_EQ(disconnect_calls.load(), 0);
    }
    {
        const auto resp = http_request(
            status_port,
            "POST",
            "/disconnect",
            "X-XiaScreen-Session: 00000001deadbeef01234567\r\nTransfer-Encoding: chunked\r\n");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 400 Bad Request");
        EXPECT_EQ(disconnect_calls.load(), 0);
    }

    // Stale / mismatched sessionId -> 409 Conflict (session remains active).
    {
        const auto resp = http_request(
            status_port,
            "POST",
            "/disconnect",
            "X-XiaScreen-Session: stale-session-id\r\nContent-Length: 0\r\n");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 409 Conflict");
        EXPECT_EQ(disconnect_calls.load(), 1);
        EXPECT_FALSE(after_response_ran.load());
    }

    // Valid POST /disconnect with matching sessionId -> 200 OK, session stops, after_response runs.
    {
        const auto resp = http_request(
            status_port,
            "POST",
            "/disconnect",
            "X-XiaScreen-Session: 00000001deadbeef01234567\r\nContent-Length: 0\r\n");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 200 OK");
        EXPECT_NE(resp.headers.find("Content-Type: application/json; charset=utf-8"), std::string::npos);
        EXPECT_EQ(resp.headers.find("Access-Control-"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("ok":true)"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("disconnected":true)"), std::string::npos);
        response_received_before_after_hook.store(true);
    }
    EXPECT_TRUE(response_received_before_after_hook.load());
    EXPECT_TRUE(wait_until([&]() { return after_response_ran.load(); }));

    // GET /status now reports idle and empty sessionId.
    {
        const auto resp = http_request(status_port, "GET", "/status");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 200 OK");
        EXPECT_NE(resp.body.find(R"("state":"idle")"), std::string::npos);
        EXPECT_NE(resp.body.find(R"("sessionId":"")"), std::string::npos);
    }

    // Replayed / duplicate POST /disconnect with the old sessionId -> 409 Conflict.
    {
        const auto resp = http_request(
            status_port,
            "POST",
            "/disconnect",
            "X-XiaScreen-Session: 00000001deadbeef01234567\r\nContent-Length: 0\r\n");
        EXPECT_EQ(resp.status_line, "HTTP/1.1 409 Conflict");
    }

    status_server->stop();
    viewer_server->stop();
    io.stop();
}

} // namespace
} // namespace works::dreamteam::xiascreen::net
