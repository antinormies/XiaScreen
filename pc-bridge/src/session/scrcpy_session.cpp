#include "session/scrcpy_session.hpp"
#include "xiascreen/protocol/control_codec.hpp"
#include "xiascreen/protocol/ws_wire.hpp"
#include "xiascreen/version.hpp"

#include <cstdio>
#include <iomanip>
#include <random>
#include <sstream>

namespace works::dreamteam::xiascreen::session {

namespace {

constexpr std::string_view kRemoteServerJarPath = "/data/local/tmp/scrcpy-server.jar";

[[nodiscard]] std::uint32_t generate_scid() {
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<std::uint32_t> dist(1U, 0x7FFFFFFEU);
    return dist(gen);
}

[[nodiscard]] std::string format_hex8(std::uint32_t val) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0') << std::setw(8) << val;
    return oss.str();
}

} // namespace

std::string build_scrcpy_server_command(
    const ScrcpyLaunchConfig& config,
    std::string_view scid_hex) {
    std::string shell_cmd =
        "CLASSPATH=" + std::string(kRemoteServerJarPath) +
        " app_process / com.genymobile.scrcpy.Server " + std::string(kScrcpyServerVersion) +
        " scid=" + std::string(scid_hex) +
        " log_level=info" +
        " video=true" +
        " audio=" + (config.enable_audio ? "true" : "false") +
        " control=" + (config.enable_control ? "true" : "false") +
        " video_codec=" + config.video_codec +
        (config.downsize_on_error ? "" : " downsize_on_error=false") +
        " max_size=" + std::to_string(config.max_size) +
        (config.max_fps > 0U ? (" max_fps=" + std::to_string(config.max_fps)) : "") +
        (config.virtual_display.empty() ? "" : (" new_display=" + config.virtual_display)) +
        " video_bit_rate=" + std::to_string(config.video_bitrate_bps) +
        " audio_codec=opus" +
        " audio_bit_rate=" + std::to_string(config.audio_bitrate_bps) +
        (config.video_codec_options.empty() ? "" : (" video_codec_options=" + config.video_codec_options)) +
        " tunnel_forward=false" +
        " send_device_meta=true" +
        " send_stream_meta=true" +
        " send_frame_meta=true" +
        " cleanup=true" +
        " power_on=true";
    return shell_cmd;
}

ScrcpySession::ScrcpySession(
    asio::io_context& io,
    std::filesystem::path adb_exe,
    std::filesystem::path server_jar,
    std::string serial,
    ScrcpyLaunchConfig config,
    std::shared_ptr<net::HttpWsServer> ws_server,
    SessionCallbacks callbacks,
    std::shared_ptr<native::NativeMediaSink> native_sink)
    : adb_exe_(std::move(adb_exe)),
      server_jar_(std::move(server_jar)),
      serial_(std::move(serial)),
      config_(std::move(config)),
      ws_server_(std::move(ws_server)),
      native_sink_(std::move(native_sink)),
      callbacks_(std::move(callbacks)),
      acceptor_(io),
      video_socket_(io),
      audio_socket_(io),
      control_socket_(io) {
    if (!config_.enable_audio) {
        metrics_.audio_codec = protocol::CodecId::Disabled;
    }
}

ScrcpySession::~ScrcpySession() {
    stop();
}

bool ScrcpySession::open_loopback_acceptor(std::uint16_t& local_port_out, std::string& error_out) {
    std::error_code ec;
    const asio::ip::tcp::endpoint ep(asio::ip::make_address("127.0.0.1"), 0);
    acceptor_.open(ep.protocol(), ec);
    if (ec) {
        error_out = "Failed to open session acceptor: " + ec.message();
        return false;
    }
    acceptor_.set_option(asio::ip::tcp::acceptor::reuse_address(true), ec);
    acceptor_.bind(ep, ec);
    if (ec) {
        error_out = "Failed to bind session acceptor: " + ec.message();
        return false;
    }
    acceptor_.listen(8, ec);
    if (ec) {
        error_out = "Failed to listen on session acceptor: " + ec.message();
        return false;
    }
    local_port_out = acceptor_.local_endpoint(ec).port();
    if (ec || local_port_out == 0U) {
        error_out = "Failed to determine session acceptor port: " + ec.message();
        return false;
    }
    return true;
}

void ScrcpySession::initialize_stream_demuxers() {
    {
        std::lock_guard<std::mutex> lock(metrics_mutex_);
        metrics_ = SessionMetrics{};
        if (!config_.enable_audio) {
            metrics_.audio_codec = protocol::CodecId::Disabled;
        }
        ready_fired_ = false;
    }

    expected_sockets_ = 1 + (config_.enable_audio ? 1 : 0) + (config_.enable_control ? 1 : 0);
    accepted_sockets_ = 0;

    video_demuxer_ = std::make_unique<protocol::ScrcpyStreamDemuxer>(
        protocol::StreamKind::Video,
        true,
        protocol::DemuxCallbacks{
            .on_device_meta =
                [this](std::string_view name) {
                    {
                        std::lock_guard<std::mutex> lock(metrics_mutex_);
                        metrics_.device_name.assign(name);
                    }
                    if (callbacks_.on_metadata_updated) {
                        callbacks_.on_metadata_updated();
                    }
                },
            .on_codec_header =
                [this](protocol::CodecId codec) {
                    {
                        std::lock_guard<std::mutex> lock(metrics_mutex_);
                        metrics_.video_codec = codec;
                    }
                    if (callbacks_.on_metadata_updated) {
                        callbacks_.on_metadata_updated();
                    }
                },
            .on_session_meta =
                [this](const protocol::SessionMeta& session_meta) {
                    protocol::CodecId vcodec = protocol::CodecId::H264;
                    protocol::CodecId acodec = protocol::CodecId::Disabled;
                    {
                        std::lock_guard<std::mutex> lock(metrics_mutex_);
                        metrics_.width = session_meta.width;
                        metrics_.height = session_meta.height;
                        vcodec = metrics_.video_codec.value_or(protocol::CodecId::H264);
                        acodec = metrics_.audio_codec.value_or(protocol::CodecId::Disabled);
                    }
                    if (native_sink_) {
                        native_sink_->on_video_format(vcodec, session_meta.width, session_meta.height);
                    }
                    if (ws_server_) {
                        auto env = protocol::build_session_geometry_envelope(
                            session_meta,
                            vcodec,
                            acodec,
                            platform::now_epoch_us());
                        ws_server_->set_cached_geometry_frame(std::move(env));
                    }
                    if (callbacks_.on_metadata_updated) {
                        callbacks_.on_metadata_updated();
                    }
                },
            .on_media_packet =
                [this](const protocol::MediaPacketHeader& header, std::span<const std::byte> payload) {
                    bool became_ready = false;
                    std::string device_name;
                    {
                        std::lock_guard<std::mutex> lock(metrics_mutex_);
                        if (!header.is_config) {
                            ++metrics_.video_frames;
                            if (!ready_fired_) {
                                ready_fired_ = true;
                                became_ready = true;
                                device_name = metrics_.device_name;
                            }
                        }
                        metrics_.video_bytes += payload.size();
                    }

                    if (native_sink_) {
                        native_sink_->on_video_packet(header, payload);
                    }

                    if (ws_server_ && (header.is_config || ws_server_->has_clients())) {
                        std::uint8_t flags = 0;
                        if (header.is_config) {
                            flags |= protocol::kWsFlagConfig;
                        }
                        if (header.is_keyframe) {
                            flags |= protocol::kWsFlagKeyFrame;
                        }
                        auto env = protocol::build_media_envelope(
                            protocol::WsMediaType::Video,
                            flags,
                            header.pts_us,
                            platform::now_epoch_us(),
                            payload);

                        if (header.is_config) {
                            ws_server_->set_cached_video_config_frame(std::move(env));
                        } else {
                            const bool droppable_delta = !header.is_keyframe;
                            ws_server_->broadcast_binary_envelope(env, droppable_delta);
                        }
                    }

                    if (became_ready && callbacks_.on_ready) {
                        callbacks_.on_ready(device_name);
                    }
                    if (!header.is_config && callbacks_.on_frame_activity) {
                        callbacks_.on_frame_activity();
                    }
                },
            .on_error =
                [this](std::string_view err) {
                    notify_ended(err);
                },
        });

    audio_demuxer_.reset();
    if (config_.enable_audio) {
        audio_demuxer_ = std::make_unique<protocol::ScrcpyStreamDemuxer>(
            protocol::StreamKind::Audio,
            false,
            protocol::DemuxCallbacks{
                .on_device_meta = {},
                .on_codec_header =
                    [this](protocol::CodecId codec) {
                        protocol::SessionMeta session_meta{};
                        protocol::CodecId vcodec = protocol::CodecId::H264;
                        bool has_geometry = false;
                        {
                            std::lock_guard<std::mutex> lock(metrics_mutex_);
                            metrics_.audio_codec = codec;
                            if (metrics_.width > 0 && metrics_.height > 0) {
                                session_meta.width = metrics_.width;
                                session_meta.height = metrics_.height;
                                vcodec = metrics_.video_codec.value_or(protocol::CodecId::H264);
                                has_geometry = true;
                            }
                        }
                        if (native_sink_) {
                            native_sink_->on_audio_codec(codec);
                        }
                        if (has_geometry && ws_server_) {
                            auto env = protocol::build_session_geometry_envelope(
                                session_meta,
                                vcodec,
                                codec,
                                platform::now_epoch_us());
                            ws_server_->set_cached_geometry_frame(std::move(env));
                        }
                        if (callbacks_.on_metadata_updated) {
                            callbacks_.on_metadata_updated();
                        }
                    },
                .on_session_meta = {},
                .on_media_packet =
                    [this](const protocol::MediaPacketHeader& header, std::span<const std::byte> payload) {
                        {
                            std::lock_guard<std::mutex> lock(metrics_mutex_);
                            if (!header.is_config) {
                                ++metrics_.audio_packets;
                            }
                            metrics_.audio_bytes += payload.size();
                        }
                        if (native_sink_) {
                            native_sink_->on_audio_packet(header, payload);
                        }
                        if (ws_server_ && (header.is_config || ws_server_->has_clients())) {
                            std::uint8_t flags = 0;
                            if (header.is_config) {
                                flags |= protocol::kWsFlagConfig;
                            }
                            auto env = protocol::build_media_envelope(
                                protocol::WsMediaType::Audio,
                                flags,
                                header.pts_us,
                                platform::now_epoch_us(),
                                payload);
                            if (header.is_config) {
                                ws_server_->set_cached_audio_config_frame(std::move(env));
                            } else {
                                ws_server_->broadcast_binary_envelope(env, true);
                            }
                        }
                    },
                .on_error =
                    [this](std::string_view) {
                        mark_audio_disabled(false);
                    },
            });
    }
}

void ScrcpySession::mark_audio_disabled(bool only_if_unset) {
    bool updated = false;
    {
        std::lock_guard<std::mutex> lock(metrics_mutex_);
        if (!only_if_unset || !metrics_.audio_codec.has_value()) {
            if (metrics_.audio_codec != protocol::CodecId::Disabled) {
                metrics_.audio_codec = protocol::CodecId::Disabled;
                updated = true;
            }
        }
    }
    if (updated) {
        if (native_sink_) {
            native_sink_->on_audio_codec(protocol::CodecId::Disabled);
        }
        if (callbacks_.on_metadata_updated) {
            callbacks_.on_metadata_updated();
        }
    }
}

bool ScrcpySession::start_loopback_listener(std::uint16_t& local_port_out, std::string& error_out) {
    stopped_.store(false);
    end_notified_.store(false);

    if (!open_loopback_acceptor(local_port_out, error_out)) {
        return false;
    }

    initialize_stream_demuxers();
    accept_next_socket();
    return true;
}

bool ScrcpySession::start(std::string& error_out) {
    stopped_.store(false);
    end_notified_.store(false);

    scid_ = generate_scid();
    const std::string scid_hex = format_hex8(scid_);
    abstract_socket_name_ = "scrcpy_" + scid_hex;

    std::uint16_t local_port = 0;
    if (!open_loopback_acceptor(local_port, error_out)) {
        return false;
    }

    const adb::AdbCommands adb_cmds(adb_exe_);
    if (!adb_cmds.push_file(serial_, server_jar_, kRemoteServerJarPath, error_out)) {
        error_out = "adb push scrcpy-server failed: " + error_out;
        return false;
    }

    if (!adb_cmds.setup_reverse(serial_, abstract_socket_name_, local_port, error_out)) {
        error_out = "adb reverse failed: " + error_out;
        return false;
    }
    reverse_configured_ = true;

    initialize_stream_demuxers();

    // Start listening for scrcpy-server's sequential reverse connections BEFORE launching app_process.
    accept_next_socket();

    const std::string shell_cmd = build_scrcpy_server_command(config_, scid_hex);

    const std::vector<std::string> launch_args = {
        adb_exe_.string(),
        "-s",
        serial_,
        "shell",
        shell_cmd,
    };

    if (!server_proc_.start(launch_args)) {
        error_out = "Failed to spawn adb shell scrcpy-server process";
        stop();
        return false;
    }

    return true;
}

void ScrcpySession::stop() {
    if (stopped_.exchange(true)) {
        return;
    }

    std::error_code ec;
    acceptor_.close(ec);
    video_socket_.close(ec);
    audio_socket_.close(ec);
    {
        std::lock_guard<std::mutex> lock(control_write_mutex_);
        control_connected_ = false;
        control_socket_.close(ec);
    }

    server_proc_.terminate();

    if (reverse_configured_ && !abstract_socket_name_.empty()) {
        reverse_configured_ = false;
        adb::AdbCommands(adb_exe_).remove_reverse(serial_, abstract_socket_name_);
    }
}

void ScrcpySession::accept_next_socket() {
    if (stopped_.load()) {
        return;
    }

    auto self = shared_from_this();
    asio::ip::tcp::socket* target = nullptr;
    const int idx = accepted_sockets_;
    if (idx == 0) {
        target = &video_socket_;
    } else if (idx == 1 && config_.enable_audio) {
        target = &audio_socket_;
    } else {
        target = &control_socket_;
    }

    acceptor_.async_accept(*target, [this, self, idx](std::error_code ec) {
        if (stopped_.load()) {
            return;
        }
        if (ec) {
            notify_ended("accept failed: " + ec.message());
            return;
        }

        std::error_code opt_ec;
        if (idx == 0) {
            video_socket_.set_option(asio::ip::tcp::no_delay(true), opt_ec);
            start_video_read();
        } else if (idx == 1 && config_.enable_audio) {
            audio_socket_.set_option(asio::ip::tcp::no_delay(true), opt_ec);
            start_audio_read();
        } else {
            {
                std::lock_guard<std::mutex> lock(control_write_mutex_);
                control_socket_.set_option(asio::ip::tcp::no_delay(true), opt_ec);
                control_connected_ = true;
            }
            start_control_read();
        }

        ++accepted_sockets_;
        if (accepted_sockets_ < expected_sockets_) {
            accept_next_socket();
        } else {
            std::error_code close_ec;
            acceptor_.close(close_ec);
        }
    });
}

void ScrcpySession::start_video_read() {
    if (stopped_.load()) {
        return;
    }
    auto self = shared_from_this();
    video_socket_.async_read_some(
        asio::buffer(video_read_buf_.data(), video_read_buf_.size()),
        [this, self](std::error_code ec, std::size_t n) {
            if (stopped_.load()) {
                return;
            }
            if (ec || n == 0U) {
                notify_ended(ec ? ("video socket closed: " + ec.message()) : "video stream EOF");
                return;
            }
            if (!video_demuxer_->feed(std::span<const std::byte>{video_read_buf_.data(), n})) {
                if (!stopped_.load()) {
                    notify_ended("video stream ended");
                }
                return;
            }
            start_video_read();
        });
}

void ScrcpySession::start_audio_read() {
    if (stopped_.load()) {
        return;
    }
    auto self = shared_from_this();
    audio_socket_.async_read_some(
        asio::buffer(audio_read_buf_.data(), audio_read_buf_.size()),
        [this, self](std::error_code ec, std::size_t n) {
            if (stopped_.load()) {
                return;
            }
            if (ec || n == 0U) {
                mark_audio_disabled(true);
                return; // Audio disabling or EOF must NOT kill the video stream!
            }
            if (!audio_demuxer_->feed(std::span<const std::byte>{audio_read_buf_.data(), n})) {
                return;
            }
            start_audio_read();
        });
}

void ScrcpySession::start_control_read() {
    if (stopped_.load()) {
        return;
    }
    auto self = shared_from_this();
    control_socket_.async_read_some(
        asio::buffer(control_read_buf_.data(), control_read_buf_.size()),
        [this, self](std::error_code ec, std::size_t) {
            if (stopped_.load() || ec) {
                return;
            }
            // Drain device->client clipboard/ack messages so socket buffer never backs up.
            start_control_read();
        });
}

void ScrcpySession::send_control_bytes(std::span<const std::byte> bytes) {
    if (stopped_.load() || bytes.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(control_write_mutex_);
    if (!control_connected_) {
        return;
    }
    std::error_code ec;
    asio::write(control_socket_, asio::buffer(bytes.data(), bytes.size()), ec);
}

void ScrcpySession::request_video_reset() {
    const auto msg = protocol::encode_empty_control(protocol::ControlMessageType::ResetVideo);
    send_control_bytes(msg);
}

SessionMetrics ScrcpySession::metrics() const {
    std::lock_guard<std::mutex> lock(metrics_mutex_);
    return metrics_;
}

void ScrcpySession::notify_ended(std::string_view reason) {
    if (stopped_.load()) {
        return;
    }
    if (end_notified_.exchange(true)) {
        return;
    }
    if (callbacks_.on_ended) {
        callbacks_.on_ended(reason);
    }
}

} // namespace works::dreamteam::xiascreen::session
