#pragma once

#include "direct/pairing_store.hpp"
#include "direct/tls_identity.hpp"
#include "native/native_media_sink.hpp"
#include "net/http_ws_server.hpp"
#include "session/scrcpy_session.hpp"
#include "session/stream_options.hpp"
#include "xiascreen/protocol/direct_protocol.hpp"
#include "xiascreen/watchdog/session_watchdog.hpp"

#include <asio.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace works::dreamteam::xiascreen::direct {

inline constexpr std::size_t kMaxUnauthenticatedPeers = 8U;
inline constexpr std::size_t kMaxPreAuthEncryptedBytes = 256U * 1024U;
inline constexpr std::chrono::seconds kUnauthPeerTimeout{15};

enum class ChannelKind : std::uint8_t {
    TcpLan,
    UsbAoa,
};

struct DirectStatusSnapshot {
    watchdog::SessionState state = watchdog::SessionState::Idle;
    std::string session_id;
    std::string device_id;
    std::string device_name;
    std::string transport;      // "wifi" or "usb" or ""
    std::string transport_mode; // "wifi", "usb_aoa", "usb_net", or ""
    session::SessionMetrics metrics;
};

struct DirectReceiverCallbacks {
    std::function<void(const PendingPairingInfo&)> on_pairing_requested{};
    std::function<void(const DirectStatusSnapshot&, std::string_view message)> on_status_changed{};
};

// Abstract bidirectional byte link for non-TCP channels such as USB AOA bulk transfers.
class DirectByteLink {
public:
    virtual ~DirectByteLink() = default;
    virtual bool write_bytes(std::span<const std::byte> data) = 0;
    virtual void close() = 0;
};

class DirectTcpPeer;
class DirectLinkPeer;

// Consumer no-ADB receiver: authenticates Android senders over TLS 1.3 (LAN TCP or USB AOA)
// and forwards encoded H.264/H.265 video + Opus audio directly to NativeMediaSink and HttpWsServer.
class DirectReceiver : public std::enable_shared_from_this<DirectReceiver> {
public:
    DirectReceiver(
        asio::io_context& io,
        std::string bind_host,
        std::uint16_t port,
        DirectIdentity identity,
        std::shared_ptr<PairingStore> pairing_store,
        session::StreamOptions stream_options,
        std::shared_ptr<net::HttpWsServer> ws_server,
        std::shared_ptr<native::NativeMediaSink> native_sink,
        DirectReceiverCallbacks callbacks = {});

    ~DirectReceiver();

    [[nodiscard]] bool start(std::string& error_out);
    enum class StopReason { Disconnect, Reconnect };
    void stop(StopReason reason = StopReason::Disconnect);

    [[nodiscard]] bool listening() const noexcept { return bound_port_ != 0; }
    [[nodiscard]] bool accepts_peer(std::uint64_t id) const noexcept {
        return !stopped_ && id >= first_peer_id_;
    }
    [[nodiscard]] std::uint16_t bound_port() const noexcept { return bound_port_; }
    [[nodiscard]] const DirectIdentity& identity() const noexcept { return identity_; }
    [[nodiscard]] std::shared_ptr<PairingStore> pairing_store() const noexcept { return pairing_store_; }
    [[nodiscard]] DirectStatusSnapshot status_snapshot() const;

    void set_native_sink(std::shared_ptr<native::NativeMediaSink> sink);
    void request_keyframe();
    void disconnect_active(std::string_view reason);
    [[nodiscard]] bool forget_device_and_disconnect(std::string_view device_id);
    void forget_all_and_disconnect();

    // Attaches a USB AOA byte link running the exact same TLS 1.3 + DirectProtocol session.
    [[nodiscard]] std::shared_ptr<DirectLinkPeer> attach_byte_link(
        ChannelKind kind,
        std::shared_ptr<DirectByteLink> link,
        std::string& error_out);

    // Internal hooks called by peer connections on io_context.
    void on_explicit_stop_session(std::uint64_t conn_id);
    void on_peer_closed(std::uint64_t conn_id, std::string_view reason);
    void on_unauthenticated_peer_removed() noexcept;
    [[nodiscard]] bool has_active_session() const noexcept;
    [[nodiscard]] bool try_activate_session(
        std::uint64_t conn_id,
        const PairedDeviceInfo& device,
        std::string transport_mode,
        std::string& session_id_out,
        std::function<void(std::string_view)> send_control,
        std::function<void()> close_fn,
        std::string& error_out);
    void on_session_info(
        std::uint64_t conn_id,
        std::string_view device_name);
    void on_video_config(
        std::uint64_t conn_id,
        const protocol::DirectVideoConfig& cfg);
    void on_video_packet(
        std::uint64_t conn_id,
        std::uint64_t pts_us,
        bool is_keyframe,
        std::span<const std::byte> payload);
    void on_audio_config(
        std::uint64_t conn_id,
        const protocol::DirectAudioConfig& cfg);
    void on_audio_packet(
        std::uint64_t conn_id,
        std::uint64_t pts_us,
        std::span<const std::byte> payload);
    void notify_pairing_requested(const PendingPairingInfo& info);
    [[nodiscard]] std::string preferred_video_codec() const;
    [[nodiscard]] std::uint32_t max_size_ceiling() const noexcept;
    [[nodiscard]] std::uint32_t max_fps_ceiling() const noexcept;
    [[nodiscard]] asio::io_context& io_context() noexcept { return io_; }

private:
    void do_accept();
    void schedule_periodic_tick();
    void publish_status_locked(std::string_view message);
    void clear_active_session_locked(std::string_view status_message);

    asio::io_context& io_;
    std::string bind_host_;
    std::uint16_t requested_port_;
    std::atomic<std::uint16_t> bound_port_{0};
    DirectIdentity identity_;
    std::shared_ptr<PairingStore> pairing_store_;
    session::StreamOptions stream_options_;
    std::shared_ptr<net::HttpWsServer> ws_server_;
    std::shared_ptr<native::NativeMediaSink> native_sink_;
    DirectReceiverCallbacks callbacks_;

    asio::ip::tcp::acceptor acceptor_;
    asio::steady_timer tick_timer_;
    std::atomic<std::uint64_t> next_conn_id_{1};
    // A USB-only receiver can be used without starting TCP.
    std::atomic<bool> stopped_{false};
    std::atomic<std::uint64_t> first_peer_id_{1};
    std::uint64_t generation_ = 0; // accept and timer callbacks on the I/O thread

    mutable std::mutex state_mutex_;
    std::uint64_t active_conn_id_ = 0;
    DirectStatusSnapshot snapshot_;
    std::function<void(std::string_view)> active_send_control_;
    std::function<void()> active_close_;

    std::mutex peers_mutex_;
    std::vector<std::weak_ptr<DirectTcpPeer>> tcp_peers_;
    std::vector<std::weak_ptr<DirectLinkPeer>> link_peers_;
    std::atomic<std::size_t> unauth_peer_count_{0};
};

// TLS 1.3 direct peer driven externally by a DirectByteLink (e.g. USB AOA bulk transfer loop).
class DirectLinkPeer : public std::enable_shared_from_this<DirectLinkPeer> {
public:
    DirectLinkPeer(
        std::uint64_t conn_id,
        ChannelKind kind,
        std::shared_ptr<DirectReceiver> receiver,
        std::shared_ptr<DirectByteLink> link,
        std::unique_ptr<TlsSessionEngine> tls);

    void feed_encrypted_bytes(std::span<const std::byte> data);
    void send_control_json(std::string_view json);
    void close();

private:
    void handle_control_json(std::string_view json);
    void send_frame_bytes(std::span<const std::byte> frame);

    std::uint64_t conn_id_;
    ChannelKind kind_;
    std::shared_ptr<DirectReceiver> receiver_;
    std::shared_ptr<DirectByteLink> link_;
    std::unique_ptr<TlsSessionEngine> tls_;
    std::unique_ptr<protocol::DirectFrameDecoder> decoder_;
    std::mutex io_mutex_;
    bool authenticated_ = false;
    bool closed_ = false;
};

} // namespace works::dreamteam::xiascreen::direct
