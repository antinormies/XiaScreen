#include "adb/adb_client.hpp"
#include "adb/companion_reverse_manager.hpp"
#include "net/http_ws_server.hpp"
#include "net/status_http_server.hpp"
#include "platform/platform.hpp"
#include "session/scrcpy_session.hpp"
#include "status/companion_status.hpp"
#include "xiascreen/protocol/control_codec.hpp"
#include "xiascreen/version.hpp"
#include "xiascreen/watchdog/session_watchdog.hpp"

#include <asio.hpp>

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace xiascreen = works::dreamteam::xiascreen;

namespace {

struct CliOptions {
    std::string host{xiascreen::kDefaultListenHost};
    std::uint16_t port = xiascreen::kDefaultListenPort;
    xiascreen::session::ScrcpyLaunchConfig scrcpy{};
    std::optional<std::filesystem::path> server_jar;
    bool run_doctor = false;
    bool show_help = false;
    bool show_version = false;
};

void print_help() {
    std::cout
        << xiascreen::kAppName << " " << xiascreen::kAppVersion << " (" << xiascreen::kAppId << ")\n"
        << "Plug-and-play cross-OS C++20 1080p60 Android screen-copy listener.\n\n"
        << "Usage: xiascreen [options]\n\n"
        << "Options:\n"
        << "  --doctor                Run Linux/Windows environment & readiness checks\n"
        << "  --host <ip>             Bind address (default: 127.0.0.1)\n"
        << "  --port <port>           HTTP/WS listener port (default: 8765)\n"
        << "  --codec <h264|h265>     Video codec (default: h264)\n"
        << "  --bitrate <bps>         Video bitrate in bps (default: 16000000)\n"
        << "  --max-size <px>         Max video dimension, 0=native (default: 0)\n"
        << "  --max-fps <fps>         Target max FPS (default: 60)\n"
        << "  --virtual-display <WxH> Create dedicated 16:9 virtual display (e.g. 1920x1080)\n"
        << "  --no-audio              Disable Opus audio streaming\n"
        << "  --server-jar <path>     Explicit path to scrcpy-server v5.1 binary\n"
        << "  --version               Print version and app ID\n"
        << "  -h, --help              Show this help\n";
}

[[nodiscard]] bool parse_cli(int argc, char** argv, CliOptions& opts, std::string& error_out) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto next_val = [&](std::string_view& out) -> bool {
            if (i + 1 >= argc) {
                error_out = "Missing value for " + std::string(arg);
                return false;
            }
            out = argv[++i];
            return true;
        };

        if (arg == "--doctor") {
            opts.run_doctor = true;
        } else if (arg == "-h" || arg == "--help") {
            opts.show_help = true;
        } else if (arg == "--version") {
            opts.show_version = true;
        } else if (arg == "--no-audio") {
            opts.scrcpy.enable_audio = false;
        } else if (arg == "--host") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.host = std::string(v);
        } else if (arg == "--port") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint16_t p = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), p);
            if (ec != std::errc{} || ptr != v.data() + v.size()) {
                error_out = "Invalid --port: " + std::string(v);
                return false;
            }
            opts.port = p;
        } else if (arg == "--codec") {
            std::string_view v;
            if (!next_val(v)) return false;
            if (v != "h264" && v != "h265") {
                error_out = "Unsupported --codec (use h264 or h265): " + std::string(v);
                return false;
            }
            opts.scrcpy.video_codec = std::string(v);
        } else if (arg == "--bitrate") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint32_t b = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), b);
            if (ec != std::errc{} || ptr != v.data() + v.size() || b < 500000U) {
                error_out = "Invalid --bitrate: " + std::string(v);
                return false;
            }
            opts.scrcpy.video_bitrate_bps = b;
        } else if (arg == "--max-size") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint32_t s = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), s);
            if (ec != std::errc{} || ptr != v.data() + v.size()) {
                error_out = "Invalid --max-size: " + std::string(v);
                return false;
            }
            opts.scrcpy.max_size = s;
        } else if (arg == "--max-fps") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint32_t f = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), f);
            if (ec != std::errc{} || ptr != v.data() + v.size() || f == 0U) {
                error_out = "Invalid --max-fps: " + std::string(v);
                return false;
            }
            opts.scrcpy.max_fps = f;
        } else if (arg == "--virtual-display") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.scrcpy.virtual_display = std::string(v);
        } else if (arg == "--server-jar") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.server_jar = std::filesystem::path(v);
        } else {
            error_out = "Unknown option: " + std::string(arg);
            return false;
        }
    }
    return true;
}

// Tiny zero-dependency JSON field extractors for flat browser control payloads.
[[nodiscard]] std::optional<std::string> json_string_field(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t kpos = json.find(needle);
    if (kpos == std::string_view::npos) return std::nullopt;
    const std::size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    const std::size_t q1 = json.find('"', colon + 1U);
    if (q1 == std::string_view::npos) return std::nullopt;
    const std::size_t q2 = json.find('"', q1 + 1U);
    if (q2 == std::string_view::npos) return std::nullopt;
    return std::string(json.substr(q1 + 1U, q2 - q1 - 1U));
}

[[nodiscard]] std::optional<double> json_number_field(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t kpos = json.find(needle);
    if (kpos == std::string_view::npos) return std::nullopt;
    const std::size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    std::size_t pos = colon + 1U;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) {
        ++pos;
    }
    std::size_t end = pos;
    while (end < json.size() &&
           ((json[end] >= '0' && json[end] <= '9') || json[end] == '-' || json[end] == '+' || json[end] == '.')) {
        ++end;
    }
    if (end == pos) return std::nullopt;
    try {
        return std::stod(std::string(json.substr(pos, end - pos)));
    } catch (...) {
        return std::nullopt;
    }
}

[[nodiscard]] std::optional<bool> json_bool_field(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t kpos = json.find(needle);
    if (kpos == std::string_view::npos) return std::nullopt;
    const std::size_t colon = json.find(':', kpos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    std::size_t pos = colon + 1U;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) {
        ++pos;
    }
    if (json.substr(pos, 4U) == "true") return true;
    if (json.substr(pos, 5U) == "false") return false;
    return std::nullopt;
}

class AlwaysListenDaemon {
public:
    AlwaysListenDaemon(
        asio::io_context& io,
        CliOptions opts,
        std::filesystem::path adb_exe,
        std::filesystem::path server_jar,
        std::string_view os_name)
        : io_(io),
          opts_(std::move(opts)),
          adb_exe_(std::move(adb_exe)),
          server_jar_(std::move(server_jar)),
          os_name_(os_name),
          watchdog_(xiascreen::watchdog::WatchdogConfig{
              .connect_timeout = std::chrono::milliseconds{6000},
          }),
          watchdog_timer_(io) {}

    [[nodiscard]] bool start(std::string& error_out) {
        server_ = std::make_shared<xiascreen::net::HttpWsServer>(
            io_,
            opts_.host,
            opts_.port,
            xiascreen::net::HttpWsCallbacks{
                .build_health_json = [this]() { return build_health_json(); },
                .on_client_text =
                    [this](std::string_view text) {
                        asio::post(io_, [this, msg = std::string(text)]() { handle_client_command(msg); });
                    },
                .on_client_joined =
                    [this]() {
                        asio::post(io_, [this]() {
                            if (active_session_) {
                                active_session_->request_video_reset();
                            }
                        });
                    },
            });

        if (!server_->start(error_out)) {
            return false;
        }

        status_server_ = std::make_shared<xiascreen::net::StatusHttpServer>(
            io_,
            [this]() { return build_companion_status_json(); },
            0U);

        if (!status_server_->start(error_out)) {
            server_->stop();
            return false;
        }

        companion_reverse_ = std::make_unique<xiascreen::adb::CompanionReverseManager>(
            std::make_unique<xiascreen::adb::AdbReverseBackend>(adb_exe_),
            xiascreen::status::kCompanionStatusRemotePort,
            status_server_->bound_port());

        publish_status("Plug in your Android phone via USB — video & audio start automatically.");

        tracker_ = std::make_shared<xiascreen::adb::AdbDeviceTracker>(
            io_,
            adb_exe_,
            [this](std::vector<xiascreen::adb::AdbDevice> devices) {
                on_adb_devices_changed(std::move(devices));
            });
        tracker_->start();

        schedule_watchdog_tick();
        return true;
    }

    void stop() {
        if (stopped_cleanup_done_) {
            return;
        }
        stopped_cleanup_done_ = true;
        stopping_ = true;
        watchdog_timer_.cancel();
        if (tracker_) {
            tracker_->stop();
        }
        stop_active_session();
        // Verify and remove our owned tcp:18765 reverse while the ephemeral status port is still held.
        cleanup_companion_reverse("shutdown");
        if (status_server_) {
            status_server_->stop();
        }
        if (server_) {
            server_->stop();
        }
    }

    [[nodiscard]] std::uint16_t bound_port() const noexcept {
        return server_ ? server_->bound_port() : 0U;
    }

    [[nodiscard]] std::uint16_t status_bound_port() const noexcept {
        return status_server_ ? status_server_->bound_port() : 0U;
    }

private:
    void schedule_watchdog_tick() {
        if (stopping_) {
            return;
        }
        watchdog_timer_.expires_after(std::chrono::milliseconds{250});
        watchdog_timer_.async_wait([this](std::error_code ec) {
            if (ec || stopping_) {
                return;
            }
            const auto action = watchdog_.tick(std::chrono::steady_clock::now());
            apply_watchdog_action(action, "watchdog");
            schedule_watchdog_tick();
        });
    }

    void on_adb_devices_changed(std::vector<xiascreen::adb::AdbDevice> devices) {
        if (stopping_) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        const auto preferred = xiascreen::adb::select_preferred_device(devices);

        if (!preferred.has_value()) {
            bool has_unauthorized = false;
            for (const auto& d : devices) {
                if (d.state == "unauthorized") {
                    has_unauthorized = true;
                }
            }
            if (!watchdog_.active_serial().empty()) {
                const auto action = watchdog_.on_device_detached(watchdog_.active_serial(), now);
                apply_watchdog_action(action, "USB disconnected — waiting for phone");
            } else if (has_unauthorized) {
                publish_status("Phone detected (unauthorized) — tap 'Allow USB Debugging' on your phone.");
            }
            return;
        }

        // If a different preferred device appeared (e.g., USB plugged in while on Wi-Fi), switch seamlessly.
        if (!watchdog_.active_serial().empty() && watchdog_.active_serial() != preferred->serial) {
            (void)watchdog_.on_device_detached(watchdog_.active_serial(), now);
            stop_active_session();
            cleanup_companion_reverse("device switch");
        }

        const auto action = watchdog_.on_device_attached(preferred->serial, now);
        apply_watchdog_action(action, "Phone attached (" + preferred->serial + ")");
    }

    void apply_watchdog_action(xiascreen::watchdog::WatchdogAction action, std::string_view note) {
        using xiascreen::watchdog::SessionState;
        using xiascreen::watchdog::WatchdogAction;
        if (action == WatchdogAction::None) {
            return;
        }
        if (action == WatchdogAction::StopSession) {
            stop_active_session();
            if (watchdog_.state() == SessionState::Idle) {
                cleanup_companion_reverse("disconnect");
            }
            publish_status(note);
            return;
        }
        if (action == WatchdogAction::StartSession || action == WatchdogAction::RestartSession) {
            start_session_for_active_serial();
        }
    }

    void ensure_companion_reverse(std::string_view serial) {
        if (!companion_reverse_ || serial.empty()) {
            return;
        }
        using xiascreen::adb::ReverseAttachOutcome;
        std::string detail;
        const auto outcome = companion_reverse_->attach_or_verify(serial, detail);
        if (outcome == ReverseAttachOutcome::Mapped) {
            std::cout << "[xiascreen] Companion status reverse active: phone 127.0.0.1:"
                      << companion_reverse_->remote_port() << " -> pc 127.0.0.1:"
                      << companion_reverse_->local_port() << "\n";
        } else if (outcome == ReverseAttachOutcome::ConflictSkipped) {
            std::cerr << "[xiascreen] Companion status reverse tcp:"
                      << companion_reverse_->remote_port()
                      << " skipped (existing mapping untouched): " << detail << "\n";
        } else if (outcome == ReverseAttachOutcome::Failed) {
            std::cerr << "[xiascreen] Companion status reverse tcp:"
                      << companion_reverse_->remote_port() << " unavailable: " << detail << "\n";
        }
    }

    void cleanup_companion_reverse(std::string_view reason) {
        if (!companion_reverse_) {
            return;
        }
        using xiascreen::adb::ReverseCleanupOutcome;
        std::string detail;
        const auto outcome = companion_reverse_->cleanup_owned(detail);
        if (outcome == ReverseCleanupOutcome::OwnershipLostSkipped) {
            std::cerr << "[xiascreen] Companion status reverse cleanup (" << reason
                      << ") skipped: " << detail << "\n";
        } else if (outcome == ReverseCleanupOutcome::RemoveFailed) {
            std::cerr << "[xiascreen] Companion status reverse cleanup (" << reason
                      << ") failed: " << detail << "\n";
        }
    }

    [[nodiscard]] std::string build_live_status_message() const {
        if (!active_session_) {
            return "Live";
        }
        const auto m = active_session_->metrics();
        if (m.width > 0U && m.height > 0U) {
            return "Live " + std::to_string(m.width) + "x" + std::to_string(m.height);
        }
        return "Live";
    }

    void start_session_for_active_serial() {
        stop_active_session();
        const std::string serial = watchdog_.active_serial();
        if (serial.empty()) {
            return;
        }

        ensure_companion_reverse(serial);

        const std::string session_id = xiascreen::status::generate_opaque_session_id();
        auto new_session = std::make_shared<xiascreen::session::ScrcpySession>(
            io_,
            adb_exe_,
            server_jar_,
            serial,
            opts_.scrcpy,
            server_,
            xiascreen::session::SessionCallbacks{
                .on_ready =
                    [this, session_id](std::string_view device_name) {
                        if (stopping_ || active_session_id_ != session_id) {
                            return;
                        }
                        watchdog_.on_stream_started(std::chrono::steady_clock::now());
                        std::cout << "[xiascreen] Streaming from '" << device_name
                                  << "' (" << watchdog_.active_serial() << ")\n";
                        publish_status(build_live_status_message());
                    },
                .on_metadata_updated =
                    [this, session_id]() {
                        if (stopping_ || active_session_id_ != session_id) {
                            return;
                        }
                        if (watchdog_.state() == xiascreen::watchdog::SessionState::Streaming) {
                            publish_status(build_live_status_message());
                        } else {
                            publish_status("Connecting stream...");
                        }
                    },
                .on_frame_activity =
                    [this, session_id]() {
                        if (stopping_ || active_session_id_ != session_id) {
                            return;
                        }
                        watchdog_.on_frame_received(std::chrono::steady_clock::now());
                    },
                .on_ended =
                    [this, session_id](std::string_view reason) {
                        asio::post(io_, [this, session_id, msg = std::string(reason)]() {
                            if (stopping_ || active_session_id_ != session_id) {
                                return;
                            }
                            std::cerr << "[xiascreen] Session ended (" << msg << "); scheduling auto-recovery\n";
                            const auto action = watchdog_.on_stream_error(std::chrono::steady_clock::now());
                            apply_watchdog_action(action, "Recovering stream (" + msg + ")...");
                        });
                    },
            });

        active_session_ = new_session;
        active_session_id_ = session_id;
        publish_status("Launching stream on " + serial + "...");

        std::string err;
        if (!new_session->start(err)) {
            new_session->stop();
            active_session_id_.clear();
            active_session_.reset();
            std::cerr << "[xiascreen] Failed to start session on " << serial << ": " << err << "\n";
            const auto action = watchdog_.on_stream_error(std::chrono::steady_clock::now());
            apply_watchdog_action(action, "Retrying connection...");
            return;
        }
    }

    void stop_active_session() {
        active_session_id_.clear();
        if (active_session_) {
            active_session_->stop();
            active_session_.reset();
        }
        if (server_) {
            server_->clear_stream_caches();
        }
    }

    void handle_client_command(std::string_view text) {
        const auto type = json_string_field(text, "type");
        if (!type.has_value()) {
            return;
        }

        if (*type == "hello") {
            if (active_session_) {
                active_session_->request_video_reset();
            }
            return;
        }

        if (*type == "request_reset_video") {
            if (active_session_) {
                active_session_->request_video_reset();
            }
            return;
        }

        if (*type == "switch_wifi") {
            const std::string serial = watchdog_.active_serial();
            if (serial.empty() || serial.find(':') != std::string::npos) {
                publish_status("Connect phone via USB first to enable 1-click Wi-Fi handoff.");
                return;
            }
            std::string err;
            const auto target = xiascreen::adb::AdbCommands(adb_exe_).switch_device_to_wifi(serial, 5555, err);
            if (target.has_value()) {
                std::cout << "[xiascreen] Wireless ADB ready on " << *target
                          << " — you can unplug USB now.\n";
                publish_status("Wi-Fi ready (" + *target + ") — unplug USB anytime to stay live on LAN!");
            } else {
                std::cerr << "[xiascreen] Switch to Wi-Fi failed: " << err << "\n";
                publish_status("Wi-Fi switch failed: " + err);
            }
            return;
        }

        if (!active_session_) {
            return;
        }

        using namespace xiascreen::protocol;
        if (*type == "touch") {
            const auto action = json_number_field(text, "action");
            const auto x = json_number_field(text, "x");
            const auto y = json_number_field(text, "y");
            const auto w = json_number_field(text, "w");
            const auto h = json_number_field(text, "h");
            if (!action || !x || !y || !w || !h) return;

            const auto act = static_cast<AndroidMotionAction>(static_cast<std::uint8_t>(*action));
            const auto bytes = encode_touch_event(TouchEvent{
                .action = act,
                .pointer_id = kPointerIdMouse,
                .x = static_cast<std::int32_t>(*x),
                .y = static_cast<std::int32_t>(*y),
                .screen_width = static_cast<std::uint16_t>(*w),
                .screen_height = static_cast<std::uint16_t>(*h),
                .pressure = (act == AndroidMotionAction::Up || act == AndroidMotionAction::Cancel) ? 0.0f : 1.0f,
                .action_button = (act == AndroidMotionAction::Down || act == AndroidMotionAction::Up) ? 1 : 0,
                .buttons = (act == AndroidMotionAction::Up || act == AndroidMotionAction::Cancel) ? 0 : 1,
            });
            active_session_->send_control_bytes(bytes);
            return;
        }

        if (*type == "scroll") {
            const auto x = json_number_field(text, "x");
            const auto y = json_number_field(text, "y");
            const auto w = json_number_field(text, "w");
            const auto h = json_number_field(text, "h");
            const auto hs = json_number_field(text, "hScroll");
            const auto vs = json_number_field(text, "vScroll");
            if (!x || !y || !w || !h) return;

            const auto bytes = encode_scroll_event(ScrollEvent{
                .x = static_cast<std::int32_t>(*x),
                .y = static_cast<std::int32_t>(*y),
                .screen_width = static_cast<std::uint16_t>(*w),
                .screen_height = static_cast<std::uint16_t>(*h),
                .h_scroll = static_cast<float>(hs.value_or(0.0)),
                .v_scroll = static_cast<float>(vs.value_or(0.0)),
                .buttons = 0,
            });
            active_session_->send_control_bytes(bytes);
            return;
        }

        if (*type == "back") {
            active_session_->send_control_bytes(encode_back_or_screen_on(AndroidKeyAction::Down));
            active_session_->send_control_bytes(encode_back_or_screen_on(AndroidKeyAction::Up));
            return;
        }

        if (*type == "keycode") {
            const auto kc = json_number_field(text, "keycode");
            if (!kc) return;
            const auto code = static_cast<std::int32_t>(*kc);
            active_session_->send_control_bytes(
                encode_keycode_event(KeycodeEvent{.action = AndroidKeyAction::Down, .keycode = code, .repeat = 0, .meta_state = 0}));
            active_session_->send_control_bytes(
                encode_keycode_event(KeycodeEvent{.action = AndroidKeyAction::Up, .keycode = code, .repeat = 0, .meta_state = 0}));
            return;
        }

        if (*type == "rotate") {
            active_session_->send_control_bytes(encode_empty_control(ControlMessageType::RotateDevice));
            return;
        }

        if (*type == "display_power") {
            const auto on = json_bool_field(text, "on");
            if (!on) return;
            active_session_->send_control_bytes(encode_set_display_power(*on));
        }
    }

    void publish_status(std::string_view message) {
        if (!server_) {
            return;
        }
        const auto m = active_session_ ? active_session_->metrics() : xiascreen::session::SessionMetrics{};
        const auto state =
            (watchdog_.state() == xiascreen::watchdog::SessionState::Streaming &&
             (!active_session_ || m.video_frames == 0U))
                ? xiascreen::watchdog::SessionState::Connecting
                : watchdog_.state();
        const std::string_view transport = xiascreen::status::transport_for_serial(watchdog_.active_serial());

        std::ostringstream oss;
        oss << R"({"type":"status","state":")" << xiascreen::watchdog::to_string(state)
            << R"(","serial":")" << xiascreen::status::escape_json_string(watchdog_.active_serial())
            << R"(","deviceName":")" << xiascreen::status::escape_json_string(m.device_name)
            << R"(","transport":")" << transport
            << R"(","width":)" << m.width
            << R"(,"height":)" << m.height
            << R"(,"videoCodec":")" << xiascreen::status::codec_to_status_string(m.video_codec)
            << R"(","audioCodec":")" << xiascreen::status::codec_to_status_string(m.audio_codec)
            << R"(","message":")" << xiascreen::status::escape_json_string(message) << R"("})";

        server_->set_cached_status_json(oss.str());
    }

    [[nodiscard]] std::string build_health_json() const {
        const auto m = active_session_ ? active_session_->metrics() : xiascreen::session::SessionMetrics{};
        const auto state =
            (watchdog_.state() == xiascreen::watchdog::SessionState::Streaming &&
             (!active_session_ || m.video_frames == 0U))
                ? xiascreen::watchdog::SessionState::Connecting
                : watchdog_.state();
        std::ostringstream oss;
        oss << R"({"ok":true,"appId":")" << xiascreen::kAppId
            << R"(","version":")" << xiascreen::kAppVersion
            << R"(","os":")" << os_name_
            << R"(","state":")" << xiascreen::watchdog::to_string(state)
            << R"(","serial":")" << xiascreen::status::escape_json_string(watchdog_.active_serial())
            << R"(","deviceName":")" << xiascreen::status::escape_json_string(m.device_name)
            << R"(","width":)" << m.width
            << R"(,"height":)" << m.height
            << R"(,"videoCodec":")" << xiascreen::status::codec_to_status_string(m.video_codec)
            << R"(","audioCodec":")" << xiascreen::status::codec_to_status_string(m.audio_codec)
            << R"(","videoFrames":)" << m.video_frames
            << R"(,"videoBytes":)" << m.video_bytes
            << R"(,"audioPackets":)" << m.audio_packets
            << R"(,"audioBytes":)" << m.audio_bytes
            << R"(,"clients":)" << (server_ ? server_->client_count() : 0U)
            << "}";
        return oss.str();
    }

    [[nodiscard]] std::string build_companion_status_json() const {
        std::optional<xiascreen::session::SessionMetrics> metrics;
        if (active_session_) {
            metrics = active_session_->metrics();
        }
        const auto snapshot = xiascreen::status::build_companion_status_snapshot(
            watchdog_.state(),
            watchdog_.active_serial(),
            active_session_id_,
            metrics,
            server_ ? server_->client_count() : 0U);
        return xiascreen::status::serialize_companion_status_json(snapshot);
    }

    asio::io_context& io_;
    CliOptions opts_;
    std::filesystem::path adb_exe_;
    std::filesystem::path server_jar_;
    std::string os_name_;
    xiascreen::watchdog::SessionWatchdog watchdog_;
    asio::steady_timer watchdog_timer_;
    std::shared_ptr<xiascreen::net::HttpWsServer> server_;
    std::shared_ptr<xiascreen::net::StatusHttpServer> status_server_;
    std::unique_ptr<xiascreen::adb::CompanionReverseManager> companion_reverse_;
    std::shared_ptr<xiascreen::adb::AdbDeviceTracker> tracker_;
    std::shared_ptr<xiascreen::session::ScrcpySession> active_session_;
    std::string active_session_id_;
    bool stopping_ = false;
    bool stopped_cleanup_done_ = false;
};

} // namespace

int main(int argc, char** argv) {
    CliOptions opts;
    std::string cli_err;
    if (!parse_cli(argc, argv, opts, cli_err)) {
        std::cerr << "Error: " << cli_err << "\n";
        print_help();
        return 2;
    }

    if (opts.show_help) {
        print_help();
        return 0;
    }

    if (opts.show_version) {
        std::cout << xiascreen::kAppName << " " << xiascreen::kAppVersion
                  << " (" << xiascreen::kAppId << ")\n";
        return 0;
    }

    xiascreen::platform::PlatformRuntimeGuard runtime_guard;

    if (opts.run_doctor) {
        std::cout << xiascreen::kAppName << " Doctor (" << xiascreen::kAppId << ")\n";
        bool all_ok = true;
        for (const auto& check : xiascreen::platform::run_platform_doctor(opts.server_jar)) {
            std::cout << (check.ok ? "  [PASS] " : "  [FAIL] ")
                      << check.name << ": " << check.detail << "\n";
            if (!check.ok) {
                all_ok = false;
            }
        }
        return all_ok ? 0 : 1;
    }

    const auto adb_exe = xiascreen::platform::find_adb_executable();
    if (!adb_exe.has_value()) {
        std::cerr << "Error: adb executable not found. Run 'xiascreen --doctor' for details.\n";
        return 1;
    }

    const auto server_jar = xiascreen::platform::find_scrcpy_server_jar(opts.server_jar);
    if (!server_jar.has_value()) {
        std::cerr << "Error: scrcpy-server v" << xiascreen::kScrcpyServerVersion
                  << " binary not found. Run scripts/build-scrcpy-server.sh or pass --server-jar.\n";
        return 1;
    }

    asio::io_context io;
    AlwaysListenDaemon daemon(io, opts, *adb_exe, *server_jar, runtime_guard.os_name());

    std::string start_err;
    if (!daemon.start(start_err)) {
        std::cerr << "Error: " << start_err << "\n";
        return 1;
    }

    asio::signal_set signals(io, SIGINT, SIGTERM);
    signals.async_wait([&](std::error_code, int) {
        std::cout << "\n[xiascreen] Shutting down cleanly...\n";
        daemon.stop();
        io.stop();
    });

    std::cout << "\n"
              << "========================================================\n"
              << "  " << xiascreen::kAppName << " v" << xiascreen::kAppVersion
              << " (" << xiascreen::kAppId << ")\n"
              << "  OS Runtime : " << runtime_guard.os_name()
              << " (high-res timer: " << (runtime_guard.high_res_timer_active() ? "ON" : "fallback") << ")\n"
              << "  Browser UI : http://" << opts.host << ":" << daemon.bound_port() << "\n"
              << "  OBS Source : http://" << opts.host << ":" << daemon.bound_port() << "/obs\n"
              << "  Health API : http://" << opts.host << ":" << daemon.bound_port() << "/health\n"
              << "  Status API : http://127.0.0.1:" << daemon.status_bound_port()
              << "/status (phone reverse tcp:" << xiascreen::status::kCompanionStatusRemotePort << ")\n"
              << "  Mode       : Always-Listen (Plug in phone via USB)\n"
              << "========================================================\n"
              << std::flush;

    io.run();
    daemon.stop();
    return 0;
}
