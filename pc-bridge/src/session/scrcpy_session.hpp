#pragma once

#include "adb/adb_client.hpp"
#include "native/native_media_sink.hpp"
#include "net/http_ws_server.hpp"
#include "platform/platform.hpp"
#include "xiascreen/protocol/scrcpy_protocol.hpp"

#include <asio.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace works::dreamteam::xiascreen::session {

struct ScrcpyLaunchConfig {
    std::string video_codec = "h264"; // "h264" or "h265"
    std::uint32_t max_size = 1920;    // Gaming-tuned default (1920px cap); 0 = full native panel
    std::uint32_t max_fps = 60;       // 0 = uncapped (follow device refresh rate; avoids Android FrameDropper jitter drops)
    std::uint32_t video_bitrate_bps = 12000000;
    std::uint32_t audio_bitrate_bps = 128000;
    std::string video_codec_options = "i-frame-interval=2,max-bframes=0";
    std::string virtual_display;      // optional e.g. "1920x1080" for scrcpy new_display
    bool enable_audio = true;
    bool enable_control = true;
    bool downsize_on_error = true;
};

[[nodiscard]] std::string build_scrcpy_server_command(
    const ScrcpyLaunchConfig& config,
    std::string_view scid_hex);

struct SessionMetrics {
    std::string device_name;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::optional<protocol::CodecId> video_codec;
    std::optional<protocol::CodecId> audio_codec;
    std::uint64_t video_frames = 0;
    std::uint64_t video_bytes = 0;
    std::uint64_t audio_packets = 0;
    std::uint64_t audio_bytes = 0;
};

struct SessionCallbacks {
    std::function<void(std::string_view device_name)> on_ready;
    std::function<void()> on_metadata_updated;
    std::function<void()> on_frame_activity;
    std::function<void(std::string_view reason)> on_ended;
};

class ScrcpySession : public std::enable_shared_from_this<ScrcpySession> {
public:
    ScrcpySession(
        asio::io_context& io,
        std::filesystem::path adb_exe,
        std::filesystem::path server_jar,
        std::string serial,
        ScrcpyLaunchConfig config,
        std::shared_ptr<net::HttpWsServer> ws_server,
        SessionCallbacks callbacks,
        std::shared_ptr<native::NativeMediaSink> native_sink = nullptr);

    ~ScrcpySession();

    [[nodiscard]] bool start(std::string& error_out);
    // Starts the loopback socket acceptor and scrcpy demuxers without invoking adb or spawning
    // scrcpy-server; intended for deterministic in-process loopback verification.
    [[nodiscard]] bool start_loopback_listener(std::uint16_t& local_port_out, std::string& error_out);
    void stop();

    void send_control_bytes(std::span<const std::byte> bytes);
    void request_video_reset();

    [[nodiscard]] SessionMetrics metrics() const;
    [[nodiscard]] const std::string& serial() const noexcept { return serial_; }
    [[nodiscard]] bool is_tcp() const noexcept { return adb::is_wireless_serial(serial_); }

private:
    [[nodiscard]] bool open_loopback_acceptor(std::uint16_t& local_port_out, std::string& error_out);
    void initialize_stream_demuxers();
    void mark_audio_disabled(bool only_if_unset);
    void accept_next_socket();
    void start_video_read();
    void start_audio_read();
    void start_control_read();
    void notify_ended(std::string_view reason);

    std::filesystem::path adb_exe_;
    std::filesystem::path server_jar_;
    std::string serial_;
    ScrcpyLaunchConfig config_;
    std::shared_ptr<net::HttpWsServer> ws_server_;
    std::shared_ptr<native::NativeMediaSink> native_sink_;
    SessionCallbacks callbacks_;

    std::uint32_t scid_ = 0;
    std::string abstract_socket_name_;
    asio::ip::tcp::acceptor acceptor_;
    asio::ip::tcp::socket video_socket_;
    asio::ip::tcp::socket audio_socket_;
    asio::ip::tcp::socket control_socket_;
    platform::ChildProcess server_proc_;

    int expected_sockets_ = 0;
    int accepted_sockets_ = 0;
    std::atomic<bool> stopped_{false};
    std::atomic<bool> end_notified_{false};

    std::array<std::byte, 65536> video_read_buf_{};
    std::array<std::byte, 16384> audio_read_buf_{};
    std::array<std::byte, 4096> control_read_buf_{};

    std::unique_ptr<protocol::ScrcpyStreamDemuxer> video_demuxer_;
    std::unique_ptr<protocol::ScrcpyStreamDemuxer> audio_demuxer_;

    mutable std::mutex metrics_mutex_;
    SessionMetrics metrics_{};
    std::mutex control_write_mutex_;
    bool control_connected_ = false;
    bool ready_fired_ = false;
    bool reverse_configured_ = false;
};

} // namespace works::dreamteam::xiascreen::session
