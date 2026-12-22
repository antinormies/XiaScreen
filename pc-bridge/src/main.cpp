#include "adb/adb_client.hpp"
#include "adb/companion_reverse_manager.hpp"
#include "adb/device_suppression.hpp"
#include "direct/direct_receiver.hpp"
#include "direct/pairing_store.hpp"
#include "direct/tls_identity.hpp"
#include "direct/usb_aoa_host.hpp"
#include "native/native_media_sink.hpp"
#include "net/http_ws_server.hpp"
#include "net/status_http_server.hpp"
#include "platform/platform.hpp"
#include "session/scrcpy_session.hpp"
#include "session/stream_controls.hpp"
#include "session/stream_options.hpp"
#include "status/companion_status.hpp"
#include "xiascreen/protocol/control_codec.hpp"
#include "xiascreen/version.hpp"
#include "xiascreen/watchdog/session_watchdog.hpp"

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
#include "native/ffmpeg_decoders.hpp"
#include "native/sdl_native_viewer.hpp"
#endif

#include <asio.hpp>

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

namespace xiascreen = works::dreamteam::xiascreen;

namespace {

constexpr std::string_view kWaitingForPhone = "Waiting for an authorized USB or paired Wireless ADB connection.";
constexpr std::string_view kWaitingForDirectPhone =
    "Listening for a phone. Pair this PC, then tap Start sharing on Android.";

enum class RunMode : std::uint8_t {
    Direct = 0, // Default consumer mode (MediaProjection + TLS 1.3 Wi-Fi / USB AOA, zero ADB)
    Adb,        // Explicit advanced scrcpy/ADB compatibility mode
};

enum class ViewerMode : std::uint8_t {
    Auto = 0,
    Native,
    Browser,
    Both,
};

struct CliOptions {
    RunMode mode = RunMode::Direct;
    std::string host{xiascreen::kDefaultListenHost};
    std::uint16_t port = xiascreen::kDefaultListenPort;
    std::string direct_host{"0.0.0.0"};
    std::uint16_t direct_port = xiascreen::direct::kDefaultDirectTlsPort;
    std::optional<std::string> advertise_host;
    std::optional<std::string> pc_name;
    std::optional<xiascreen::direct::AoaTarget> aoa_target;
    bool list_usb = false;
    bool forget_all = false;
    std::optional<std::string> forget_device_id;
    xiascreen::session::StreamOptions stream;
    std::optional<std::filesystem::path> server_jar;
    ViewerMode viewer_mode = ViewerMode::Auto;
    std::string hwdec{"auto"};
    int vsync = 0;
    std::uint32_t wifi_buffer_ms = 60U;
    bool prefer_wireless = false;
    bool show_hud = true;
    bool run_doctor = false;
    bool show_help = false;
    bool show_version = false;
};

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
[[nodiscard]] bool desktop_display_available() noexcept {
#if defined(_WIN32)
    return true;
#else
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const char* x11 = std::getenv("DISPLAY");
    const char* sdl_driver = std::getenv("SDL_VIDEODRIVER");
    return (wayland && *wayland) || (x11 && *x11) || (sdl_driver && *sdl_driver);
#endif
}
#endif

void print_help() {
    std::cout
        << xiascreen::kAppName << " " << xiascreen::kAppVersion << " (" << xiascreen::kAppId << ")\n"
        << "Cross-OS C++20 1080p60 Android screen-sharing receiver & native PC viewer (no Developer options required).\n\n"
        << "Usage: xiascreen [options]\n\n"
        << "Consumer Direct Mode (default — no ADB or Developer options required):\n"
        << "  --mode <direct|adb>           Receiver mode (default: direct)\n"
        << "  --direct-host <ip>            TLS 1.3 receiver bind address (default: 0.0.0.0)\n"
        << "  --direct-port <port>          TLS 1.3 receiver port (default: 18766)\n"
        << "  --advertise-host <ip>         LAN IP advertised in the pairing QR invitation\n"
        << "  --pc-name <name>              PC display name shown during phone pairing\n"
        << "  --list-usb                    Safely list USB devices (descriptor-only) as <bus>:<address> and exit\n"
        << "  --aoa <bus>:<address>         Explicitly target ONE USB device for AOA data mode (default: off)\n"
        << "  --forget <device-id>          Forget one paired phone and exit\n"
        << "  --forget-all                  Forget all paired phones and exit\n\n"
        << "Advanced ADB Mode (explicit opt-in; requires Developer options & scrcpy-server):\n"
        << "  --adb                         Enable advanced scrcpy/ADB mode (remote touch/keys)\n"
        << "  --wireless                    In --adb mode, prefer already-paired TLS Wireless debugging\n"
        << "  --server-jar <path>           Explicit path to scrcpy-server v5.1 binary (implies --adb)\n\n"
        << "Viewer & General Options:\n"
        << "  --doctor                      Run Linux/Windows environment & readiness checks\n"
        << "  --viewer <auto|native|browser|both>\n"
        << "                                PC playback mode (default: auto -> native when desktop available)\n"
        << "  --preset <auto|gaming|quality|wireless>\n"
        << "                                Stream quality preset (default: auto)\n"
        << "  --wifi-buffer-ms <0..150>     Wi-Fi-only bounded PTS smoothing delay in ms (default: 60; 0=off; USB=0)\n"
        << "  --hwdec <auto|vaapi|d3d11va|software>\n"
        << "                                Native video decoder backend (default: auto)\n"
        << "  --vsync <0|1|adaptive>        Native renderer VSync (default: 0 for lowest gaming latency)\n"
        << "  --no-hud                      Start with the native right sidebar hidden (F3 toggles)\n"
        << "  --host <ip>                   Loopback HTTP/OBS/Pair bind address (default: 127.0.0.1)\n"
        << "  --port <port>                 HTTP/WS listener port (default: 8765)\n"
        << "  --codec <h264|h265>           Override preferred video codec (default: h264 for universal playback)\n"
        << "  --bitrate <bps>               Override preset video bitrate in bps\n"
        << "  --max-size <px>               Override max video dimension ceiling, 0=native\n"
        << "  --max-fps <fps>               Override target max FPS ceiling, 0=uncapped\n"
        << "  --virtual-display <WxH>       (--adb) Create dedicated 16:9 virtual display (e.g. 1920x1080)\n"
        << "  --no-audio                    Disable Opus audio streaming\n"
        << "  --version                     Print version and app ID\n"
        << "  -h, --help                    Show this help\n";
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
        } else if (arg == "--adb") {
            opts.mode = RunMode::Adb;
        } else if (arg == "--mode") {
            std::string_view v;
            if (!next_val(v)) return false;
            if (v == "direct") {
                opts.mode = RunMode::Direct;
            } else if (v == "adb") {
                opts.mode = RunMode::Adb;
            } else {
                error_out = "Invalid --mode (use direct or adb): " + std::string(v);
                return false;
            }
        } else if (arg == "--direct-host") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.direct_host = std::string(v);
        } else if (arg == "--direct-port") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint16_t p = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), p);
            if (ec != std::errc{} || ptr != v.data() + v.size()) {
                error_out = "Invalid --direct-port: " + std::string(v);
                return false;
            }
            opts.direct_port = p;
        } else if (arg == "--advertise-host") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.advertise_host = std::string(v);
        } else if (arg == "--pc-name") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.pc_name = std::string(v);
        } else if (arg == "--list-usb") {
            opts.list_usb = true;
        } else if (arg == "--aoa") {
            std::string_view v;
            if (!next_val(v)) return false;
            const auto parsed = xiascreen::direct::parse_aoa_target(v);
            if (!parsed.has_value()) {
                error_out = "Invalid --aoa target (expected <bus>:<address>, e.g. 1:14): " + std::string(v);
                return false;
            }
            opts.aoa_target = *parsed;
        } else if (arg == "--no-aoa") {
            opts.aoa_target.reset();
        } else if (arg == "--forget-all") {
            opts.forget_all = true;
        } else if (arg == "--forget") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.forget_device_id = std::string(v);
        } else if (arg == "--no-audio") {
            opts.stream.enable_audio = false;
        } else if (arg == "--no-hud") {
            opts.show_hud = false;
        } else if (arg == "--wireless" || arg == "--wifi") {
            opts.prefer_wireless = true;
        } else if (arg == "--viewer") {
            std::string_view v;
            if (!next_val(v)) return false;
            if (v == "auto") {
                opts.viewer_mode = ViewerMode::Auto;
            } else if (v == "native") {
                opts.viewer_mode = ViewerMode::Native;
            } else if (v == "browser") {
                opts.viewer_mode = ViewerMode::Browser;
            } else if (v == "both") {
                opts.viewer_mode = ViewerMode::Both;
            } else {
                error_out = "Invalid --viewer (use auto, native, browser, or both): " + std::string(v);
                return false;
            }
        } else if (arg == "--preset") {
            std::string_view v;
            if (!next_val(v)) return false;
            if (v == "auto") {
                opts.stream.preset = "auto";
            } else if (v == "gaming" || v == "default") {
                opts.stream.preset = "gaming";
            } else if (v == "quality" || v == "native-res") {
                opts.stream.preset = "quality";
            } else if (v == "wireless" || v == "wifi") {
                opts.stream.preset = "wireless";
            } else {
                error_out = "Invalid --preset (use auto, gaming, quality, or wireless): " + std::string(v);
                return false;
            }
        } else if (arg == "--wifi-buffer-ms") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint32_t ms = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), ms);
            if (ec != std::errc{} || ptr != v.data() + v.size() || ms > 150U) {
                error_out = "Invalid --wifi-buffer-ms (use 0..150): " + std::string(v);
                return false;
            }
            opts.wifi_buffer_ms = ms;
        } else if (arg == "--hwdec") {
            std::string_view v;
            if (!next_val(v)) return false;
            if (v != "auto" && v != "vaapi" && v != "d3d11va" && v != "software" && v != "sw") {
                error_out = "Invalid --hwdec (use auto, vaapi, d3d11va, or software): " + std::string(v);
                return false;
            }
            opts.hwdec = std::string(v);
        } else if (arg == "--vsync") {
            std::string_view v;
            if (!next_val(v)) return false;
            if (v == "0" || v == "off") {
                opts.vsync = 0;
            } else if (v == "1" || v == "on") {
                opts.vsync = 1;
            } else if (v == "adaptive" || v == "-1") {
                opts.vsync = -1;
            } else {
                error_out = "Invalid --vsync (use 0, 1, or adaptive): " + std::string(v);
                return false;
            }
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
            opts.stream.video_codec = std::string(v);
        } else if (arg == "--bitrate") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint32_t b = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), b);
            if (ec != std::errc{} || ptr != v.data() + v.size() || b < 500000U) {
                error_out = "Invalid --bitrate: " + std::string(v);
                return false;
            }
            opts.stream.video_bitrate_bps = b;
        } else if (arg == "--max-size") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint32_t s = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), s);
            if (ec != std::errc{} || ptr != v.data() + v.size()) {
                error_out = "Invalid --max-size: " + std::string(v);
                return false;
            }
            opts.stream.max_size = s;
        } else if (arg == "--max-fps") {
            std::string_view v;
            if (!next_val(v)) return false;
            std::uint32_t f = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), f);
            if (ec != std::errc{} || ptr != v.data() + v.size()) {
                error_out = "Invalid --max-fps: " + std::string(v);
                return false;
            }
            opts.stream.max_fps = f;
        } else if (arg == "--virtual-display") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.stream.virtual_display = std::string(v);
        } else if (arg == "--server-jar") {
            std::string_view v;
            if (!next_val(v)) return false;
            opts.server_jar = std::filesystem::path(v);
            opts.mode = RunMode::Adb;
        } else {
            error_out = "Unknown option: " + std::string(arg);
            return false;
        }
    }

    opts.prefer_wireless = opts.prefer_wireless || opts.stream.preset == "wireless";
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
            0U,
            std::chrono::milliseconds{3000},
            [this](std::string_view session_id) { return handle_companion_disconnect(session_id); },
            [this](std::string_view id, xiascreen::session::StreamChoice choice) {
                return change_stream(id, std::move(choice));
            });

        if (!status_server_->start(error_out)) {
            server_->stop();
            return false;
        }

        companion_reverse_ = std::make_unique<xiascreen::adb::CompanionReverseManager>(
            std::make_unique<xiascreen::adb::AdbReverseBackend>(adb_exe_),
            xiascreen::status::kCompanionStatusRemotePort,
            status_server_->bound_port());

        publish_status(kWaitingForPhone);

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

    void set_native_sink(std::shared_ptr<xiascreen::native::NativeMediaSink> sink) {
        native_sink_ = std::move(sink);
    }

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
    void set_native_stats_reader(std::function<xiascreen::native::NativeStatsSnapshot()> reader) {
        native_stats_reader_ = std::move(reader);
    }
#endif

    void post_touch(const xiascreen::protocol::TouchEvent& ev) {
        asio::post(io_, [this, ev]() {
            if (!stopping_ && active_session_) {
                active_session_->send_control_bytes(xiascreen::protocol::encode_touch_event(ev));
            }
        });
    }

    void post_scroll(const xiascreen::protocol::ScrollEvent& ev) {
        asio::post(io_, [this, ev]() {
            if (!stopping_ && active_session_) {
                active_session_->send_control_bytes(xiascreen::protocol::encode_scroll_event(ev));
            }
        });
    }

    void post_back() {
        asio::post(io_, [this]() {
            if (!stopping_ && active_session_) {
                using namespace xiascreen::protocol;
                active_session_->send_control_bytes(encode_back_or_screen_on(AndroidKeyAction::Down));
                active_session_->send_control_bytes(encode_back_or_screen_on(AndroidKeyAction::Up));
            }
        });
    }

    void post_keycode(std::int32_t keycode) {
        asio::post(io_, [this, keycode]() {
            if (!stopping_ && active_session_) {
                using namespace xiascreen::protocol;
                active_session_->send_control_bytes(
                    encode_keycode_event(KeycodeEvent{.action = AndroidKeyAction::Down, .keycode = keycode, .repeat = 0, .meta_state = 0}));
                active_session_->send_control_bytes(
                    encode_keycode_event(KeycodeEvent{.action = AndroidKeyAction::Up, .keycode = keycode, .repeat = 0, .meta_state = 0}));
            }
        });
    }

    void post_rotate() {
        asio::post(io_, [this]() {
            if (!stopping_ && active_session_) {
                active_session_->send_control_bytes(
                    xiascreen::protocol::encode_empty_control(xiascreen::protocol::ControlMessageType::RotateDevice));
            }
        });
    }

    void post_display_power(bool on) {
        asio::post(io_, [this, on]() {
            if (!stopping_ && active_session_) {
                active_session_->send_control_bytes(xiascreen::protocol::encode_set_display_power(on));
            }
        });
    }

    void post_switch_wifi() {
        asio::post(io_, [this]() {
            if (!stopping_) {
                trigger_switch_wifi();
            }
        });
    }

    void post_request_reset_video() {
        asio::post(io_, [this]() {
            if (!stopping_ && active_session_) {
                active_session_->request_video_reset();
            }
        });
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

    [[nodiscard]] xiascreen::adb::DeviceSuppression::HardwareSerialResolver hw_serial_resolver() const {
        return [adb = adb_exe_](std::string_view serial) {
            return xiascreen::adb::AdbCommands(adb).query_device_hardware_serial(serial);
        };
    }

    void probe_display(const std::string& serial, const std::string& id) {
        // ADB display discovery can take longer than a frame. Never wait for it in the stream loop.
        asio::post(probe_pool_, [this, executor = io_.get_executor(), adb = adb_exe_.string(),
                                display = opts_.stream.virtual_display, serial, id]() {
            const auto result = xiascreen::platform::run_command_capture(
                {adb, "-s", serial, "shell",
                 "wm size; dumpsys display | grep 'DisplayDeviceInfo{' | head -n 1"},
                std::chrono::milliseconds{3000});
            const auto info = xiascreen::session::parse_display_info(result.output, display);
            asio::post(executor, [this, id, serial, info]() {
                if (stopping_ || id != active_session_id_) return;
                if (!info.width || !info.height) return;
                const bool resized = controls_ && (controls_->display().width != info.width ||
                                                    controls_->display().height != info.height);
                controls_.emplace(info, xiascreen::adb::is_wireless_serial(serial), opts_.stream);
                if (!resized || previous_choice_ || awaiting_ack_ || !active_session_) return;
                const auto metrics = active_session_->metrics();
                if (!controls_->allows(selected_) || !controls_->matches(selected_, metrics.width, metrics.height)) {
                    selected_ = {};
                    restored_ = false;
                    restart_stream();
                }
            });
        });
    }

    void restart_stream() {
        // Re-arm the connection timeout, leaving the companion reverse mapping in place.
        const auto serial = watchdog_.active_serial();
        const auto now = std::chrono::steady_clock::now();
        (void)watchdog_.on_device_detached(serial, now);
        apply_watchdog_action(watchdog_.on_device_attached(serial, now), "Applying stream settings");
    }

    using StatusServer = xiascreen::net::StatusHttpServer;

    StatusServer::QualityResult change_stream(std::string_view id, xiascreen::session::StreamChoice choice) {
        using Outcome = StatusServer::QualityOutcome;
        if (stopping_ || id != active_session_id_ || !active_session_ || awaiting_ack_ || previous_choice_ ||
            watchdog_.state() != xiascreen::watchdog::SessionState::Streaming) {
            return {Outcome::Conflict, {}};
        }
        if (!controls_ || !controls_->allows(choice)) return {Outcome::Unsupported, {}};
        awaiting_ack_ = true;
        return {Outcome::Accepted, [this, id = std::string(id), choice](bool written) {
            awaiting_ack_ = false;
            if (!written || stopping_ || active_session_id_ != id || !active_session_ || !controls_) return;
            restored_ = false;
            const auto serial = watchdog_.active_serial();
            const auto base = opts_.stream.config_for(serial, !native_sink_ || fallback_h264_);
            const auto old_config = controls_->configure(base, selected_);
            const auto next_config = controls_->configure(base, choice);
            if (old_config.max_size == next_config.max_size && old_config.max_fps == next_config.max_fps) {
                const auto metrics = active_session_->metrics();
                if (controls_->matches(choice, metrics.width, metrics.height)) {
                    selected_ = choice;
                    return;
                }
            }
            previous_choice_ = selected_;
            selected_ = choice;
            restart_stream();
        }};
    }

    [[nodiscard]] xiascreen::net::StatusHttpServer::DisconnectResult handle_companion_disconnect(
        std::string_view session_id) {
        using DisconnectOutcome = xiascreen::net::StatusHttpServer::DisconnectOutcome;
        using DisconnectResult = xiascreen::net::StatusHttpServer::DisconnectResult;

        if (stopping_ || active_session_id_.empty() || !active_session_ || watchdog_.active_serial().empty()) {
            return DisconnectResult{.outcome = DisconnectOutcome::NoActiveSession, .after_response = {}};
        }
        if (session_id != active_session_id_) {
            return DisconnectResult{.outcome = DisconnectOutcome::SessionMismatch, .after_response = {}};
        }

        const std::string disconnected_serial = watchdog_.active_serial();
        const auto cached_hw = suppression_.known_hardware_serial(disconnected_serial);
        // Immediately suppress this serial (plus any already-known aliases) without blocking on adb subprocesses.
        suppression_.suppress_phone(disconnected_serial, cached_hw, last_known_devices_);
        if (auto_wifi_attempted_serial_ == disconnected_serial) {
            auto_wifi_attempted_serial_.clear();
        }

        (void)watchdog_.on_device_detached(disconnected_serial, std::chrono::steady_clock::now());
        stop_active_session();
        disconnect_cleanup_pending_ = true;
        std::cout << "[xiascreen] Disconnected session on " << disconnected_serial << " by phone request.\n";
        publish_status(
            "Disconnected from phone — reconnect USB/Wi-Fi or restart XiaScreen on PC to mirror again.");

        return DisconnectResult{
            .outcome = DisconnectOutcome::Disconnected,
            .after_response =
                [this, disconnected_serial, cached_hw]() {
                    disconnect_cleanup_pending_ = false;
                    if (stopping_) {
                        return;
                    }
                    // Defer any slower ro.serialno sibling lookup until after the HTTP 200 ACK is sent.
                    auto hw_serial = cached_hw;
                    if (!hw_serial.has_value() && xiascreen::adb::is_wireless_serial(disconnected_serial)) {
                        hw_serial = xiascreen::adb::AdbCommands(adb_exe_)
                                        .query_device_hardware_serial(disconnected_serial);
                    }
                    if (suppression_.is_suppressed(disconnected_serial)) {
                        suppression_.suppress_phone(
                            disconnected_serial,
                            hw_serial,
                            last_known_devices_,
                            hw_serial_resolver());
                    }
                    if (companion_reverse_ && companion_reverse_->owned_serial() == disconnected_serial) {
                        cleanup_companion_reverse("phone disconnect");
                    }
                    if (watchdog_.active_serial().empty()) {
                        on_adb_devices_changed(last_known_devices_);
                    }
                },
        };
    }

    void on_adb_devices_changed(std::vector<xiascreen::adb::AdbDevice> devices) {
        if (stopping_) {
            return;
        }
        last_known_devices_ = devices;
        if (disconnect_cleanup_pending_) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        suppression_.reconcile_devices(devices, hw_serial_resolver());
        const auto preferred = suppression_.select_eligible_device(
            devices, opts_.prefer_wireless, watchdog_.active_serial());

        if (!preferred.has_value()) {
            if (!suppression_.has_suppressed_phones()) {
                auto_wifi_attempted_serial_.clear();
            }
            std::string_view waiting = kWaitingForPhone;
            for (const auto& d : devices) {
                if (d.state == "unauthorized") {
                    waiting = d.is_tcp ? "Authorize wireless debugging on your phone."
                                       : "Allow USB debugging on your phone.";
                    break;
                }
            }
            if (!watchdog_.active_serial().empty()) {
                const auto action = watchdog_.on_device_detached(watchdog_.active_serial(), now);
                apply_watchdog_action(action, waiting);
            } else if (!suppression_.has_suppressed_phones()) {
                publish_status(waiting);
            }
            return;
        }

        if (watchdog_.active_serial() != preferred->serial) {
            fallback_h264_ = false;
            controls_.reset();
            selected_ = {};
            previous_choice_.reset();
            restored_ = false;
            if (!watchdog_.active_serial().empty()) {
                (void)watchdog_.on_device_detached(watchdog_.active_serial(), now);
                stop_active_session();
                cleanup_companion_reverse("device switch");
            }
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
            // Roll back exactly once. An intentional detach never restarts an old session.
            if (previous_choice_) {
                selected_ = *previous_choice_;
                previous_choice_.reset();
                restored_ = true;
            } else if (watchdog_.state() == SessionState::Reconnecting && active_session_ &&
                active_session_->is_tcp() && native_sink_ && opts_.stream.preset == "auto" &&
                !opts_.stream.video_codec && active_session_->metrics().video_frames == 0U) {
                fallback_h264_ = true;
            }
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

        auto config = opts_.stream.config_for(serial, !native_sink_ || fallback_h264_);
        if (controls_) config = controls_->configure(std::move(config), selected_);
        std::cout << "[xiascreen] " << (xiascreen::adb::is_wireless_serial(serial) ? "Wi-Fi" : "USB")
                  << " selected, preset=" << opts_.stream.preset_for(serial)
                  << ", codec=" << config.video_codec << ", max-size=" << config.max_size
                  << ", max-fps=" << config.max_fps << ", bitrate=" << config.video_bitrate_bps << "\n";
        const std::string session_id = xiascreen::status::generate_opaque_session_id();
        auto new_session = std::make_shared<xiascreen::session::ScrcpySession>(
            io_,
            adb_exe_,
            server_jar_,
            serial,
            config,
            server_,
            xiascreen::session::SessionCallbacks{
                .on_ready =
                    [this, session_id](std::string_view device_name) {
                        if (stopping_ || active_session_id_ != session_id) {
                            return;
                        }
                        const auto metrics = active_session_->metrics();
                        frame_width_ = metrics.width;
                        frame_height_ = metrics.height;
                        if (previous_choice_ && controls_) {
                            if (!controls_->matches(selected_, metrics.width, metrics.height)) {
                                // The callback runs inside the demuxer. Stop it on the next IO turn.
                                asio::post(io_, [this, session_id]() {
                                    if (stopping_ || active_session_id_ != session_id) return;
                                    apply_watchdog_action(watchdog_.on_stream_error(std::chrono::steady_clock::now()),
                                                          "Restoring stream settings");
                                });
                                return;
                            }
                            previous_choice_.reset();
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
                            const auto metrics = active_session_->metrics();
                            if (frame_width_ != metrics.width || frame_height_ != metrics.height) {
                                frame_width_ = metrics.width;
                                frame_height_ = metrics.height;
                                probe_display(watchdog_.active_serial(), session_id);
                            }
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
            },
            native_sink_);

        active_session_ = new_session;
        active_session_id_ = session_id;
        if (!controls_ || restored_) probe_display(serial, session_id);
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
        if (native_sink_) {
            native_sink_->on_stream_reset();
        }
    }

    void trigger_switch_wifi() {
        // Legacy `adb tcpip 5555` exposes an unencrypted network debugging listener and is intentionally disabled.
        std::cerr << "[xiascreen] Legacy `adb tcpip 5555` handoff is disabled for security. "
                  << "Use default no-ADB QR pairing, or pair TLS Wireless debugging in Android Settings.\n";
        publish_status("Legacy TCP 5555 ADB switch disabled — use no-ADB QR pairing or Android Wireless debugging.");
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
            trigger_switch_wifi();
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
        if (native_sink_) {
            native_sink_->on_session_status(
                xiascreen::watchdog::to_string(state),
                m.device_name,
                transport,
                message);
        }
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
            << R"(","viewerMode":")" << (native_sink_ ? "native" : "browser")
            << R"(","transport":")" << xiascreen::status::transport_for_serial(watchdog_.active_serial())
            << R"(","preset":")" << opts_.stream.preset_for(watchdog_.active_serial())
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
            << R"(,"clients":)" << (server_ ? server_->client_count() : 0U);
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
        if (native_stats_reader_) {
            const auto ns = native_stats_reader_();
            oss << std::fixed << std::setprecision(2)
                << R"(,"nativeDecoder":")" << xiascreen::status::escape_json_string(ns.decoder_backend)
                << R"(","nativeRenderer":")" << xiascreen::status::escape_json_string(ns.renderer_name)
                << R"(","nativeDisplayedFps":)" << ns.displayed_fps
                << R"(,"nativeDecodedFps":)" << ns.decoded_fps
                << R"(,"nativeIngressFps":)" << ns.ingress_fps
                << R"(,"nativeSkippedFps":)" << ns.skipped_fps
                << R"(,"nativeDecodeMs":)" << ns.avg_decode_ms
                << R"(,"nativeAudioState":")" << xiascreen::native::to_string(ns.audio_state) << R"(")";
        }
#endif
        oss << "}";
        return oss.str();
    }

    [[nodiscard]] std::string build_companion_status_json() const {
        std::optional<xiascreen::session::SessionMetrics> metrics;
        if (active_session_) {
            metrics = active_session_->metrics();
        }
        auto snapshot = xiascreen::status::build_companion_status_snapshot(
            watchdog_.state(),
            watchdog_.active_serial(),
            active_session_id_,
            metrics,
            server_ ? server_->client_count() : 0U);
        if (controls_ && active_session_) {
            const auto base = opts_.stream.config_for(watchdog_.active_serial(), !native_sink_ || fallback_h264_);
            snapshot.controls = xiascreen::status::ControlStatus{
                *controls_, selected_, base.max_size, base.max_fps,
                previous_choice_ || awaiting_ack_ ? "applying" : restored_ ? "restored" : "ready"};
        }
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
    std::shared_ptr<xiascreen::native::NativeMediaSink> native_sink_;
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
    std::function<xiascreen::native::NativeStatsSnapshot()> native_stats_reader_;
#endif
    std::string active_session_id_;
    std::string auto_wifi_attempted_serial_;
    std::vector<xiascreen::adb::AdbDevice> last_known_devices_;
    xiascreen::adb::DeviceSuppression suppression_;
    bool fallback_h264_ = false;
    bool disconnect_cleanup_pending_ = false;
    bool stopping_ = false;
    bool stopped_cleanup_done_ = false;
    std::uint32_t frame_width_ = 0;
    std::uint32_t frame_height_ = 0;
    std::optional<xiascreen::session::StreamControls> controls_;
    xiascreen::session::StreamChoice selected_;
    std::optional<xiascreen::session::StreamChoice> previous_choice_;
    bool awaiting_ack_ = false;
    bool restored_ = false;
    asio::thread_pool probe_pool_{1};
};

[[nodiscard]] std::string build_pair_page_html() {
    return R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width,initial-scale=1" />
<title>XiaScreen Pairing (Local)</title>
<style>
  :root{color-scheme:dark;--bg:#0b0e14;--card:#131924;--border:#2b3648;--text:#eef2f8;--muted:#9fb0c9;--ok:#55df9a;--warn:#fcbf63;--danger:#f87171;--accent:#60a5fa;}
  body{margin:0;padding:24px;background:var(--bg);color:var(--text);font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;max-width:820px;margin-inline:auto;}
  h1{margin:0 0 6px;font-size:22px;} p{color:var(--muted);margin:0 0 16px;}
  .card{background:var(--card);border:1px solid var(--border);border-radius:12px;padding:18px;margin-bottom:16px;}
  .row{display:flex;gap:20px;flex-wrap:wrap;align-items:flex-start;}
  .qr{width:220px;height:220px;background:#fff;border-radius:10px;padding:8px;flex:0 0 auto;display:grid;place-items:center;color:#000;}
  .qr img{width:100%;height:100%;display:block;}
  code{background:#0a0e15;border:1px solid var(--border);padding:3px 6px;border-radius:6px;word-break:break-all;font-size:12px;}
  button{background:#1f2a3c;color:var(--text);border:1px solid var(--border);border-radius:8px;padding:8px 14px;cursor:pointer;font:inherit;font-weight:600;}
  button:hover{background:#2c3b54;}
  button:disabled{opacity:.45;cursor:default;}
  #listener-error{color:var(--danger);margin-top:8px;}
  button.ok{background:#14532d;border-color:#22c55e;}
  button.danger{background:#5f1a1a;border-color:var(--danger);}
  .item{display:flex;justify-content:space-between;align-items:center;gap:12px;padding:10px 0;border-top:1px solid var(--border);flex-wrap:wrap;}
  .item:first-child{border-top:none;}
  .sas{font-size:24px;font-weight:700;letter-spacing:2px;color:var(--warn);}
  .muted{color:var(--muted);font-size:13px;}
  a{color:var(--accent);}
</style>
</head>
<body>
  <h1>XiaScreen Secure Pairing</h1>
  <p>No Developer options or ADB required. Scan the one-time QR code in the XiaScreen Android app or enter the code manually. <a href="/">Open Viewer</a> · <a href="/obs">OBS Clean Source</a></p>
  <section class="card">
    <h2 style="margin:0 0 8px">Phone connection</h2>
    <p id="connection" role="status">Checking connection…</p>
    <div id="actions" style="display:flex;gap:8px;flex-wrap:wrap">
      <button class="ok" id="connect">Connect</button>
      <button id="reconnect">Reconnect</button>
      <button id="check">Check connection</button>
      <button id="disconnect" class="danger">Disconnect</button>
    </div>
    <div id="listener-error" role="alert"></div>
  </section>
  <div class="card" id="pending-card" hidden>
    <h2>Pending Approval</h2>
    <div id="pending-list"></div>
  </div>
  <div class="card" id="invitation-card" hidden>
    <div class="row">
      <div class="qr" id="qr-box"></div>
      <div style="flex:1;min-width:240px;">
        <h2 style="margin-top:0;" id="pc-name">XiaScreen PC</h2>
        <div class="muted" style="margin-bottom:10px;">TLS 1.3 Pinned Certificate Fingerprint</div>
        <div style="margin-bottom:12px;"><code id="pc-fp">—</code></div>
        <div class="muted" style="margin-bottom:6px;">Manual Non-Camera Pairing (one-time invitation, <span id="inv-ttl">—</span>s left)</div>
        <div style="margin-bottom:6px;">Host: <code id="inv-host">—</code> · Port: <code id="inv-port">—</code></div>
        <div style="margin-bottom:12px;">Token: <code id="inv-tok">—</code></div>
        <button id="btn-new" type="button">Generate New Invitation</button>
      </div>
    </div>
  </div>
  <div class="card">
    <div style="display:flex;justify-content:space-between;align-items:center;">
      <h2 style="margin:0;">Paired Phones</h2>
      <button id="btn-forget-all" class="danger" type="button">Forget All</button>
    </div>
    <div id="devices-list" style="margin-top:10px;"></div>
  </div>
<script>
const byId=id=>document.getElementById(id);
let refreshing=false;
let revision=0;
async function act(path){
  if(refreshing)return;
  refreshing=true;
  ++revision;
  for(const b of byId('actions').children)b.disabled=true;
  byId('connection').textContent=path.endsWith('reconnect')?'Reconnecting…':path.endsWith('disconnect')?'Disconnecting…':'Checking connection…';
  byId('listener-error').textContent='';
  try{
    if(path!=='check'){
      const res=await fetch(path,{method:'POST',signal:AbortSignal.timeout(8000)});
      if(!res.ok)throw new Error((await res.json()).error||'Request failed');
    }
  }catch(err){byId('listener-error').textContent=err.message;}
  finally{refreshing=false;await refresh();}
}
for(const b of byId('actions').children)b.onclick=()=>act(b.id==='check'?'check':'/api/pair/'+b.id);
document.getElementById('btn-new').onclick=()=>act('/api/pair/new');
document.getElementById('btn-forget-all').onclick=()=>act('/api/pair/forget-all');
function clearNode(n){while(n.firstChild)n.removeChild(n.firstChild);}
async function refresh(){
  if(refreshing)return;
  const seq=++revision;
  let health,d;
  try{
    [health,d]=await Promise.all(['/health','/api/pair/status'].map(async path=>{
      const res=await fetch(path,{cache:'no-store',signal:AbortSignal.timeout(4000)});
      if(!res.ok)throw new Error('Unavailable');
      return res.json();
    }));
  }catch{
    if(seq!==revision)return;
    byId('connection').textContent='PC receiver unreachable. Check that XiaScreen is running.';
    for(const b of byId('actions').children)b.disabled=b.id!=='check';
    byId('invitation-card').hidden=byId('pending-card').hidden=true;
    return;
  }
  if(seq!==revision)return;
  byId('connect').disabled=health.listening;
  byId('check').disabled=false;
  byId('reconnect').disabled=byId('disconnect').disabled=!health.listening;
  byId('invitation-card').hidden=!health.listening;
  byId('connection').textContent=!health.listening?'Disconnected · Phone listener off':
    health.state==='streaming'?'Receiving video from '+health.deviceName+' · '+health.transport:
    health.state==='connecting'?'Connected to '+health.deviceName+' · Waiting for video':
    'Listening on port '+health.directTlsPort+' · Start sharing on your phone';
  document.getElementById('pc-name').textContent=d.pcName;
  document.getElementById('pc-fp').textContent=d.shortFingerprint+' ('+d.certSha256+')';
  const qrBox=document.getElementById('qr-box');
  clearNode(qrBox);
  if(d.invitation){
    if(d.invitation.qrDataUri&&d.invitation.qrDataUri.startsWith('data:image/svg+xml;base64,')){
      const img=document.createElement('img');
      img.alt='XiaScreen Pairing QR Code';
      img.src=d.invitation.qrDataUri;
      qrBox.appendChild(img);
    } else {
      const msg=document.createElement('div');
      msg.textContent='Use manual details';
      qrBox.appendChild(msg);
    }
    document.getElementById('inv-host').textContent=d.invitation.host;
    document.getElementById('inv-port').textContent=String(d.invitation.port);
    document.getElementById('inv-tok').textContent=d.invitation.token;
    document.getElementById('inv-ttl').textContent=String(d.invitation.remainingSeconds);
  } else {
    const msg=document.createElement('div');
    msg.textContent='Invitation expired or used. Generate a new one.';
    qrBox.appendChild(msg);
    document.getElementById('inv-tok').textContent='(expired / used)';
    document.getElementById('inv-ttl').textContent='0';
  }
  const pCard=document.getElementById('pending-card');
  const pList=document.getElementById('pending-list');
  clearNode(pList);
  pCard.hidden=!d.pending||d.pending.length===0;
  for(const p of (d.pending||[])){
    const el=document.createElement('div'); el.className='item';
    const info=document.createElement('div');
    const nameEl=document.createElement('strong'); nameEl.textContent=p.deviceName;
    const modeEl=document.createElement('span'); modeEl.className='muted';
    modeEl.textContent=' ('+(p.remember?'Remember PC':'One-time session')+')';
    const sasEl=document.createElement('div'); sasEl.className='sas'; sasEl.textContent=p.verifyCode;
    const hintEl=document.createElement('div'); hintEl.className='muted';
    hintEl.textContent='Confirm this 6-digit code matches your phone';
    info.append(nameEl,modeEl,sasEl,hintEl);
    const btns=document.createElement('div');
    const ok=document.createElement('button'); ok.className='ok'; ok.textContent='Approve';
    ok.onclick=()=>act('/api/pair/approve?id='+encodeURIComponent(p.requestId));
    const no=document.createElement('button'); no.className='danger'; no.style.marginLeft='8px'; no.textContent='Reject';
    no.onclick=()=>act('/api/pair/reject?id='+encodeURIComponent(p.requestId));
    btns.append(ok,no); el.append(info,btns); pList.appendChild(el);
  }
  const dList=document.getElementById('devices-list');
  clearNode(dList);
  if(!d.devices||d.devices.length===0){
    const empty=document.createElement('div'); empty.className='muted';
    empty.textContent='No phones paired yet.';
    dList.appendChild(empty);
  } else {
    for(const dev of d.devices){
      const el=document.createElement('div'); el.className='item';
      const info=document.createElement('div');
      const nameEl=document.createElement('strong'); nameEl.textContent=dev.deviceName;
      const modeEl=document.createElement('span'); modeEl.className='muted';
      modeEl.textContent=' ('+(dev.persistent?'Trusted':'Session-only')+')';
      info.append(nameEl,modeEl);
      const f=document.createElement('button'); f.className='danger'; f.textContent='Forget';
      f.onclick=()=>act('/api/pair/forget?id='+encodeURIComponent(dev.deviceId));
      el.append(info,f); dList.appendChild(el);
    }
  }
}
refresh(); setInterval(refresh,1500);
</script>
</body></html>)HTML";
}

class DirectConsumerDaemon {
public:
    DirectConsumerDaemon(
        asio::io_context& io,
        CliOptions opts,
        xiascreen::direct::DirectIdentity identity,
        std::shared_ptr<xiascreen::direct::PairingStore> store,
        std::string advertise_host,
        std::string_view os_name)
        : io_(io),
          opts_(std::move(opts)),
          identity_(std::move(identity)),
          store_(std::move(store)),
          advertise_host_(std::move(advertise_host)),
          os_name_(os_name) {}

    [[nodiscard]] bool start(std::string& error_out) {
        server_ = std::make_shared<xiascreen::net::HttpWsServer>(
            io_,
            opts_.host,
            opts_.port,
            xiascreen::net::HttpWsCallbacks{
                .build_health_json = [this]() { return build_health_json(); },
                .on_client_text =
                    [this](std::string_view text) {
                        const auto type = json_string_field(text, "type");
                        if (type && (*type == "hello" || *type == "request_reset_video")) {
                            if (receiver_) receiver_->request_keyframe();
                        }
                    },
                .on_client_joined =
                    [this]() {
                        if (receiver_) receiver_->request_keyframe();
                    },
                .build_pair_html = []() { return build_pair_page_html(); },
                .build_pair_json = [this]() { return build_pair_status_json(); },
                .on_pair_action =
                    [this](std::string_view action, std::string_view id) {
                        return handle_pair_action(action, id);
                    },
            });

        if (!server_->start(error_out)) {
            return false;
        }

        receiver_ = std::make_shared<xiascreen::direct::DirectReceiver>(
            io_,
            opts_.direct_host,
            opts_.direct_port,
            std::move(identity_),
            store_,
            opts_.stream,
            server_,
            native_sink_,
            xiascreen::direct::DirectReceiverCallbacks{
                .on_pairing_requested =
                    [this](const xiascreen::direct::PendingPairingInfo& info) {
                        std::cout << "\n[xiascreen-pair] Incoming pairing request from '"
                                  << info.device_name << "' (" << (info.remember ? "Remember PC" : "Session only")
                                  << ")\n"
                                  << "  Verification code : " << info.verify_code << "\n"
                                  << "  Approve/Reject    : http://" << opts_.host << ":" << server_->bound_port()
                                  << "/pair  (or Alt+Y / Alt+N in native window)\n"
                                  << std::flush;
                        if (native_sink_) {
                            native_sink_->on_session_status(
                                "connecting",
                                info.device_name,
                                "",
                                "Pair request from " + info.device_name + " | Code " + info.verify_code +
                                    " | Alt+Y Approve / Alt+N Reject");
                        }
                    },
                .on_status_changed = {},
            });

        if (!start_listener(error_out)) {
            // Keep the loopback controls available to retry after a port conflict.
            std::cerr << "[xiascreen] " << error_out << "\n";
            error_out.clear();
        }
        return true;
    }

    [[nodiscard]] bool start_listener(std::string& error_out) {
        if (receiver_->listening()) return true;
        if (!receiver_->start(error_out)) {
            server_->set_cached_status_json(
                R"({"type":"status","state":"idle","listening":false,"message":"Phone port unavailable. Check the port and retry."})");
            if (native_sink_) {
                native_sink_->on_session_status("error", "", "", "Cannot open listener. Check the port and retry.");
            }
            return false;
        }
        if (opts_.aoa_target.has_value() && xiascreen::direct::has_libusb_aoa_support()) {
            xiascreen::direct::AoaIdentityStrings aoa_id;
            aoa_id.serial = receiver_->identity().pc_id();
            aoa_host_ = std::make_unique<xiascreen::direct::UsbAoaHost>(
                *opts_.aoa_target,
                std::move(aoa_id),
                receiver_);
            std::string aoa_err;
            if (!aoa_host_->start(aoa_err)) {
                std::cerr << "[xiascreen-usb] Targeted AOA host inactive: " << aoa_err << "\n";
                aoa_host_.reset();
            }
        }

        const auto inv = store_->create_invitation(advertise_host_, receiver_->bound_port());
        print_initial_invitation(inv);
        server_->set_cached_status_json(
            R"({"type":"status","state":"idle","listening":true,"serial":"","deviceName":"","transport":"","width":0,"height":0,"videoCodec":"","audioCodec":"","message":")" +
            xiascreen::status::escape_json_string(kWaitingForDirectPhone) + R"("})");
        if (native_sink_) {
            native_sink_->on_session_status("idle", "", "", kWaitingForDirectPhone);
        }
        return true;
    }

    using StopReason = xiascreen::direct::DirectReceiver::StopReason;

    void stop_listener(StopReason reason = StopReason::Disconnect) {
        if (!receiver_) return;
        // Android ends MediaProjection on a disconnect command. For Reconnect,
        // close only the link so the phone can retry its authorized session.
        if (reason == StopReason::Disconnect) receiver_->disconnect_active("Stopped from PC");
        aoa_host_.reset();
        receiver_->stop(reason);
    }

    void post_listener_action(std::string_view action) {
        asio::post(io_, [this, action = std::string(action)]() {
            if (!receiver_) return;
            if (action == "check") {
                const auto snap = receiver_->status_snapshot();
                const bool listening = receiver_->listening();
                const auto state = !listening ? "disconnected" : snap.device_id.empty() ? "idle"
                    : snap.metrics.video_frames == 0 ? "connecting" : "streaming";
                if (native_sink_ && store_->list_pending().empty()) {
                    native_sink_->on_session_status(state, snap.device_name, snap.transport,
                        listening ? "Checked port " + std::to_string(receiver_->bound_port()) +
                            (snap.device_id.empty() ? " - waiting for phone" : " - phone connected")
                                  : "Checked - listener off. Alt+C to connect.");
                }
                return;
            }
            (void)handle_pair_action(action, {});
        });
    }

    void stop() {
        stop_listener();
        receiver_.reset();
        if (server_) {
            server_->stop();
            server_.reset();
        }
    }

    void set_native_sink(std::shared_ptr<xiascreen::native::NativeMediaSink> sink) {
        native_sink_ = std::move(sink);
        if (receiver_) {
            receiver_->set_native_sink(native_sink_);
        }
    }

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
    void set_native_stats_reader(std::function<xiascreen::native::NativeStatsSnapshot()> reader) {
        native_stats_reader_ = std::move(reader);
    }
#endif

    void post_request_reset_video() {
        asio::post(io_, [this]() {
            if (receiver_) receiver_->request_keyframe();
        });
    }

    void post_pairing_decision(bool approve) {
        asio::post(io_, [this, approve]() {
            const auto pending = store_->list_pending();
            if (pending.empty()) return;
            const auto& req = pending.front();
            if (store_->decide_pending_pairing(req.request_id, approve)) {
                std::cout << "[xiascreen-pair] " << (approve ? "Approved" : "Rejected")
                          << " pairing request for '" << req.device_name << "'.\n";
            }
        });
    }

    [[nodiscard]] std::uint16_t bound_port() const noexcept {
        return server_ ? server_->bound_port() : 0U;
    }

    [[nodiscard]] std::uint16_t direct_bound_port() const noexcept {
        return receiver_ ? receiver_->bound_port() : 0U;
    }

    [[nodiscard]] const std::string& short_fingerprint() const noexcept {
        return receiver_ ? receiver_->identity().short_fingerprint() : empty_str_;
    }

private:
    void print_initial_invitation(const xiascreen::direct::PairingInvitation& inv) const {
        std::cout << "\n[xiascreen-pair] One-time pairing invitation (valid 120s, single-use)\n"
                  << "  PC Fingerprint : " << inv.short_fingerprint << "\n"
                  << "  LAN Address    : " << inv.host << ":" << inv.port << "\n"
                  << "  Local Pair UI  : http://" << opts_.host << ":" << server_->bound_port() << "/pair\n";
        if (const auto qr = xiascreen::direct::render_qr_terminal(inv.uri); !qr.empty()) {
            std::cout << "\n" << qr << "\n";
        }
        std::cout << std::flush;
    }

    [[nodiscard]] std::string build_health_json() const {
        const auto snap = receiver_ ? receiver_->status_snapshot() : xiascreen::direct::DirectStatusSnapshot{};
        const auto reported_state =
            (snap.state == xiascreen::watchdog::SessionState::Streaming && snap.metrics.video_frames == 0U)
                ? xiascreen::watchdog::SessionState::Connecting
                : snap.state;
        std::ostringstream oss;
        oss << R"({"ok":true,"appId":")" << xiascreen::kAppId
            << R"(","version":")" << xiascreen::kAppVersion
            << R"(","os":")" << os_name_
            << R"(","mode":"direct")"
            << R"(,"viewerMode":")" << (native_sink_ ? "native" : "browser")
            << R"(","transport":")" << xiascreen::status::escape_json_string(snap.transport)
            << R"(","transportMode":")" << xiascreen::status::escape_json_string(snap.transport_mode)
            << R"(","state":")" << xiascreen::watchdog::to_string(reported_state)
            << R"(","deviceName":")" << xiascreen::status::escape_json_string(snap.device_name)
            << R"(","width":)" << snap.metrics.width
            << R"(,"height":)" << snap.metrics.height
            << R"(,"videoCodec":")" << xiascreen::status::codec_to_status_string(snap.metrics.video_codec)
            << R"(","audioCodec":")" << xiascreen::status::codec_to_status_string(snap.metrics.audio_codec)
            << R"(","videoFrames":)" << snap.metrics.video_frames
            << R"(,"videoBytes":)" << snap.metrics.video_bytes
            << R"(,"audioPackets":)" << snap.metrics.audio_packets
            << R"(,"audioBytes":)" << snap.metrics.audio_bytes
            << R"(,"listening":)" << (receiver_ && receiver_->listening() ? "true" : "false")
            << R"(,"directTlsPort":)" << direct_bound_port()
            << R"(,"clients":)" << (server_ ? server_->client_count() : 0U);
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
        if (native_stats_reader_) {
            const auto ns = native_stats_reader_();
            oss << std::fixed << std::setprecision(2)
                << R"(,"nativeDecoder":")" << xiascreen::status::escape_json_string(ns.decoder_backend)
                << R"(","nativeRenderer":")" << xiascreen::status::escape_json_string(ns.renderer_name)
                << R"(","nativeDisplayedFps":)" << ns.displayed_fps
                << R"(,"nativeDecodedFps":)" << ns.decoded_fps
                << R"(,"nativeIngressFps":)" << ns.ingress_fps
                << R"(,"nativeSkippedFps":)" << ns.skipped_fps
                << R"(,"nativeDecodeMs":)" << ns.avg_decode_ms
                << R"(,"nativeAudioState":")" << xiascreen::native::to_string(ns.audio_state) << R"(")";
        }
#endif
        oss << "}";
        return oss.str();
    }

    [[nodiscard]] std::string build_pair_status_json() const {
        const auto now = std::chrono::steady_clock::now();
        const auto inv = store_->active_invitation(now);
        const auto pending = store_->list_pending(now);
        const auto devices = store_->list_paired_devices();

        std::ostringstream oss;
        oss << R"({"pcId":")" << xiascreen::status::escape_json_string(store_->pc_id())
            << R"(","pcName":")" << xiascreen::status::escape_json_string(store_->pc_name())
            << R"(","certSha256":")" << xiascreen::status::escape_json_string(store_->cert_sha256_hex())
            << R"(","shortFingerprint":")"
            << xiascreen::status::escape_json_string(
                   xiascreen::direct::format_short_fingerprint(store_->cert_sha256_hex()))
            << R"(","invitation":)";
        if (inv.has_value()) {
            const auto rem = std::max<std::int64_t>(
                0,
                std::chrono::duration_cast<std::chrono::seconds>(inv->expires_at - now).count());
            oss << R"({"inviteId":")" << xiascreen::status::escape_json_string(inv->invite_id)
                << R"(","host":")" << xiascreen::status::escape_json_string(inv->host)
                << R"(","port":)" << inv->port
                << R"(,"token":")" << xiascreen::status::escape_json_string(inv->token)
                << R"(","remainingSeconds":)" << rem
                << R"(,"qrDataUri":")"
                << xiascreen::status::escape_json_string(xiascreen::direct::render_qr_svg_data_uri(inv->uri))
                << R"("})";
        } else {
            oss << "null";
        }

        oss << R"(,"pending":[)";
        for (std::size_t i = 0; i < pending.size(); ++i) {
            if (i > 0U) oss << ',';
            oss << R"({"requestId":")" << xiascreen::status::escape_json_string(pending[i].request_id)
                << R"(","deviceId":")" << xiascreen::status::escape_json_string(pending[i].device_id)
                << R"(","deviceName":")" << xiascreen::status::escape_json_string(pending[i].device_name)
                << R"(","verifyCode":")" << xiascreen::status::escape_json_string(pending[i].verify_code)
                << R"(","remember":)" << (pending[i].remember ? "true" : "false")
                << R"(,"remainingSeconds":)" << pending[i].remaining_seconds << '}';
        }

        oss << R"(],"devices":[)";
        for (std::size_t i = 0; i < devices.size(); ++i) {
            if (i > 0U) oss << ',';
            oss << R"({"deviceId":")" << xiascreen::status::escape_json_string(devices[i].device_id)
                << R"(","deviceName":")" << xiascreen::status::escape_json_string(devices[i].device_name)
                << R"(","persistent":)" << (devices[i].persistent ? "true" : "false") << '}';
        }
        oss << "]}";
        return oss.str();
    }

    [[nodiscard]] std::pair<std::string, std::string> handle_pair_action(
        std::string_view action,
        std::string_view id) {
        if (action == "disconnect" || action == "reconnect") {
            stop_listener(action == "reconnect" ? StopReason::Reconnect : StopReason::Disconnect);
            if (action == "disconnect") return {"200 OK", build_health_json()};
        }
        if (action == "connect" || action == "reconnect") {
            std::string error;
            if (!start_listener(error)) {
                std::cerr << "[xiascreen] " << error << '\n';
                return {"503 Service Unavailable", R"({"ok":false,"error":"Unable to open the phone listener. Check the port and retry."})"};
            }
            return {"200 OK", build_health_json()};
        }
        if (action == "new") {
            if (!receiver_->listening()) return {"409 Conflict", R"({"ok":false,"error":"Connect first."})"};
            const auto inv = store_->create_invitation(advertise_host_, direct_bound_port());
            print_initial_invitation(inv);
            return {"200 OK", R"({"ok":true})"};
        }
        if (action == "approve" && !id.empty()) {
            const bool ok = store_->decide_pending_pairing(id, true);
            return ok ? std::pair<std::string, std::string>{"200 OK", R"({"ok":true})"}
                      : std::pair<std::string, std::string>{"404 Not Found", R"({"ok":false})"};
        }
        if (action == "reject" && !id.empty()) {
            const bool ok = store_->decide_pending_pairing(id, false);
            return ok ? std::pair<std::string, std::string>{"200 OK", R"({"ok":true})"}
                      : std::pair<std::string, std::string>{"404 Not Found", R"({"ok":false})"};
        }
        if (action == "forget" && !id.empty()) {
            const bool ok = receiver_ ? receiver_->forget_device_and_disconnect(id) : store_->forget_device(id);
            return ok ? std::pair<std::string, std::string>{"200 OK", R"({"ok":true})"}
                      : std::pair<std::string, std::string>{"404 Not Found", R"({"ok":false})"};
        }
        if (action == "forget-all") {
            if (receiver_) receiver_->forget_all_and_disconnect();
            else store_->forget_all();
            return {"200 OK", R"({"ok":true})"};
        }
        return {"404 Not Found", R"({"ok":false})"};
    }

    asio::io_context& io_;
    CliOptions opts_;
    xiascreen::direct::DirectIdentity identity_;
    std::shared_ptr<xiascreen::direct::PairingStore> store_;
    std::string advertise_host_;
    std::string os_name_;
    std::string empty_str_;
    std::shared_ptr<xiascreen::net::HttpWsServer> server_;
    std::shared_ptr<xiascreen::direct::DirectReceiver> receiver_;
    std::unique_ptr<xiascreen::direct::UsbAoaHost> aoa_host_;
    std::shared_ptr<xiascreen::native::NativeMediaSink> native_sink_;
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
    std::function<xiascreen::native::NativeStatsSnapshot()> native_stats_reader_;
#endif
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

    if (opts.list_usb) {
        std::string list_err;
        const auto devices = xiascreen::direct::list_usb_devices_readonly(list_err);
        if (!list_err.empty()) {
            std::cerr << "Error listing USB devices: " << list_err << "\n";
            return 1;
        }
        std::cout << "USB devices (descriptor-only; pass --aoa <bus>:<address> to target one phone):\n";
        if (devices.empty()) {
            std::cout << "  (none found)\n";
        }
        for (const auto& d : devices) {
            std::cout << "  " << static_cast<unsigned int>(d.bus) << ":" << static_cast<unsigned int>(d.address)
                      << "  " << std::hex << std::setfill('0')
                      << std::setw(4) << d.vendor_id << ":" << std::setw(4) << d.product_id
                      << std::dec << "  port=" << xiascreen::direct::format_port_path(d.port_path);
            if (!d.manufacturer.empty() || !d.product.empty()) {
                std::cout << "  " << d.manufacturer << (d.manufacturer.empty() ? "" : " ") << d.product;
            }
            if (d.in_aoa_mode) {
                std::cout << "  [AOA]";
            }
            std::cout << "\n";
        }
        return 0;
    }

    xiascreen::platform::PlatformRuntimeGuard runtime_guard;
    const auto config_dir = xiascreen::platform::default_config_dir();

    if (opts.forget_all || opts.forget_device_id.has_value()) {
        std::string id_err;
        auto id = xiascreen::direct::DirectIdentity::load_or_create(config_dir, id_err);
        if (!id.has_value()) {
            std::cerr << "Error: " << id_err << "\n";
            return 1;
        }
        xiascreen::direct::PairingStore store(
            config_dir / "paired_devices.json",
            id->pc_id(),
            opts.pc_name.value_or(xiascreen::direct::default_pc_display_name()),
            id->cert_sha256_hex(),
            false);
        if (opts.forget_all) {
            store.forget_all();
            std::cout << "[xiascreen] Forgot all paired phones.\n";
        } else if (opts.forget_device_id.has_value()) {
            const bool removed = store.forget_device(*opts.forget_device_id);
            std::cout << (removed ? "[xiascreen] Forgot paired phone.\n"
                                  : "[xiascreen] Device ID not found in paired list.\n");
        }
        return 0;
    }

    if (opts.run_doctor) {
        std::cout << xiascreen::kAppName << " Doctor (" << xiascreen::kAppId << ")\n";
        bool all_ok = true;
        const bool require_adb = (opts.mode == RunMode::Adb);
        for (const auto& check : xiascreen::platform::run_platform_doctor(opts.server_jar)) {
            const bool is_adb_only = (check.name == "adb_binary" || check.name == "scrcpy_server_v5_1");
            if (is_adb_only && !require_adb && !check.ok) {
                std::cout << "  [INFO] " << check.name << ": " << check.detail
                          << " (optional; only needed for explicit --adb mode)\n";
                continue;
            }
            std::cout << (check.ok ? "  [PASS] " : "  [FAIL] ")
                      << check.name << ": " << check.detail << "\n";
            if (!check.ok) {
                all_ok = false;
            }
        }
        std::string tls_err;
        const auto tls_probe = xiascreen::direct::DirectIdentity::create_ephemeral(tls_err);
        std::cout << (tls_probe.has_value() ? "  [PASS] " : "  [FAIL] ")
                  << "direct_tls13: "
                  << (tls_probe.has_value() ? "OpenSSL TLS 1.3 ECDSA P-256 identity ready" : tls_err) << "\n";
        if (!tls_probe.has_value()) all_ok = false;
        std::cout << (xiascreen::direct::has_qrencode_support() ? "  [PASS] " : "  [WARN] ")
                  << "qr_pairing: "
                  << (xiascreen::direct::has_qrencode_support()
                          ? "libqrencode compiled in (terminal + /pair SVG QR)"
                          : "libqrencode unavailable (manual pairing code still works)")
                  << "\n";
        std::cout << (xiascreen::direct::has_libusb_aoa_support() ? "  [PASS] " : "  [WARN] ")
                  << "usb_aoa_host: "
                  << (xiascreen::direct::has_libusb_aoa_support()
                          ? "libusb-1.0 compiled in (direct USB accessory mode without ADB)"
                          : "libusb-1.0 unavailable (Wi-Fi and opt-in USB network still work)")
                  << "\n";
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
        std::cout << "  [PASS] native_viewer: SDL3 + FFmpeg native PC viewer compiled in\n";
        const auto hw = xiascreen::native::probe_platform_hwdec();
        std::cout << (hw.available ? "  [PASS] " : "  [WARN] ")
                  << "hw_video_decode: " << hw.detail << "\n";
#else
        std::cout << "  [WARN] native_viewer: not compiled in (install SDL3 + FFmpeg dev libraries and rebuild)\n";
#endif
        return all_ok ? 0 : 1;
    }

    bool use_native_viewer = false;
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
    if (opts.viewer_mode == ViewerMode::Native || opts.viewer_mode == ViewerMode::Both) {
        use_native_viewer = true;
    } else if (opts.viewer_mode == ViewerMode::Auto) {
        use_native_viewer = desktop_display_available();
    }
#else
    if (opts.viewer_mode == ViewerMode::Native || opts.viewer_mode == ViewerMode::Both) {
        std::cerr << "Error: --viewer native requested, but this binary was built without SDL3 + FFmpeg.\n"
                  << "Install SDL3 and FFmpeg development libraries and rebuild with -DXIASCREEN_NATIVE_VIEWER=ON.\n";
        return 1;
    }
#endif

    asio::io_context io;

    // Default Consumer No-ADB Mode (MediaProjection + TLS 1.3 Wi-Fi / USB AOA).
    if (opts.mode == RunMode::Direct) {
        std::string id_err;
        auto identity = xiascreen::direct::DirectIdentity::load_or_create(config_dir, id_err);
        if (!identity.has_value()) {
            std::cerr << "Error: failed to initialize PC TLS identity: " << id_err << "\n";
            return 1;
        }
        const std::string pc_name = opts.pc_name.value_or(xiascreen::direct::default_pc_display_name());
        auto store = std::make_shared<xiascreen::direct::PairingStore>(
            config_dir / "paired_devices.json",
            identity->pc_id(),
            pc_name,
            identity->cert_sha256_hex(),
            false);

        std::string advertise_host = opts.advertise_host.value_or("");
        if (advertise_host.empty()) {
            const auto lan_ips = xiascreen::direct::detect_local_lan_ipv4s();
            advertise_host = lan_ips.empty() ? std::string("127.0.0.1") : lan_ips.front();
        }

        DirectConsumerDaemon daemon(
            io,
            opts,
            std::move(*identity),
            store,
            advertise_host,
            runtime_guard.os_name());

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
        std::shared_ptr<xiascreen::native::SdlNativeViewer> native_viewer;
        if (use_native_viewer) {
            xiascreen::native::HwDecPreference hw_pref = xiascreen::native::HwDecPreference::Auto;
            (void)xiascreen::native::parse_hwdec_preference(opts.hwdec, hw_pref);
            native_viewer = std::make_shared<xiascreen::native::SdlNativeViewer>(
                xiascreen::native::NativeViewerConfig{
                    .hwdec = hw_pref,
                    .vsync = opts.vsync,
                    .show_hud = opts.show_hud,
                    .wifi_buffer_ms = opts.wifi_buffer_ms,
                    .title = "XiaScreen (" + std::string(xiascreen::kAppVersion) + ")",
                },
                xiascreen::native::NativeControlCallbacks{
                    .on_request_reset_video = [&daemon]() { daemon.post_request_reset_video(); },
                    .on_pairing_decision = [&daemon](bool approve) { daemon.post_pairing_decision(approve); },
                    .on_listener_action = [&daemon](std::string_view action) { daemon.post_listener_action(action); },
                });
            daemon.set_native_sink(native_viewer);
            daemon.set_native_stats_reader([native_viewer]() { return native_viewer->latest_stats(); });
        }
#endif

        std::string start_err;
        if (!daemon.start(start_err)) {
            std::cerr << "Error: " << start_err << "\n";
            return 1;
        }

        asio::signal_set signals(io, SIGINT, SIGTERM);
        signals.async_wait([&](std::error_code, int) {
            std::cout << "\n[xiascreen] Shutting down cleanly...\n";
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
            if (native_viewer) {
                native_viewer->request_quit();
            }
#endif
            daemon.stop();
            io.stop();
        });

        std::cout << "\n"
                  << "========================================================\n"
                  << "  " << xiascreen::kAppName << " v" << xiascreen::kAppVersion
                  << " (" << xiascreen::kAppId << ")\n"
                  << "  Mode       : Consumer Direct (No Developer options / No ADB)\n"
                  << "  OS Runtime : " << runtime_guard.os_name()
                  << " (high-res timer: " << (runtime_guard.high_res_timer_active() ? "ON" : "fallback") << ")\n"
                  << "  PC Viewer  : " << (use_native_viewer ? "Native C++20 (SDL3 + FFmpeg)" : "Browser / OBS only") << "\n"
                  << "  TLS 1.3    : " << opts.direct_host << ":" << daemon.direct_bound_port()
                  << " (pin " << daemon.short_fingerprint() << ")\n"
                  << "  USB AOA    : "
                  << (opts.aoa_target.has_value()
                          ? ("Targeted " + std::to_string(opts.aoa_target->bus) + ":" +
                             std::to_string(opts.aoa_target->address) + " (data channel + TLS 1.3)")
                          : "Off (safe default; run --list-usb then --aoa <bus>:<address>)")
                  << "\n"
                  << "  Pair UI    : http://" << opts.host << ":" << daemon.bound_port() << "/pair\n"
                  << "  Browser UI : http://" << opts.host << ":" << daemon.bound_port() << "\n"
                  << "  OBS Source : http://" << opts.host << ":" << daemon.bound_port() << "/obs\n"
                  << "  Health API : http://" << opts.host << ":" << daemon.bound_port() << "/health\n"
                  << "========================================================\n"
                  << std::flush;

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
        if (native_viewer) {
            std::jthread io_thread([&io]() { io.run(); });
            std::string viewer_err;
            const bool ok = native_viewer->run(viewer_err);
            if (!ok) {
                std::cerr << "[xiascreen-native] Native window unavailable (" << viewer_err << ")";
                if (opts.viewer_mode == ViewerMode::Auto) {
                    std::cerr << "; continuing in browser/OBS listener mode.\n";
                    asio::post(io, [&daemon]() {
                        daemon.set_native_sink(nullptr);
                        daemon.set_native_stats_reader({});
                    });
                    io_thread.join();
                    daemon.stop();
                    return 0;
                }
                std::cerr << "\n";
                asio::post(io, [&daemon, &io]() {
                    daemon.stop();
                    io.stop();
                });
                io_thread.join();
                return 1;
            }
            asio::post(io, [&daemon, &io]() {
                daemon.stop();
                io.stop();
            });
            io_thread.join();
            return 0;
        }
#endif

        io.run();
        daemon.stop();
        return 0;
    }

    // Explicit Advanced ADB Mode (--adb).
    const auto adb_exe = xiascreen::platform::find_adb_executable();
    if (!adb_exe.has_value()) {
        std::cerr << "Error: --adb mode requires adb. Run 'xiascreen --adb --doctor' for details.\n";
        return 1;
    }

    const auto server_jar = xiascreen::platform::find_scrcpy_server_jar(opts.server_jar);
    if (!server_jar.has_value()) {
        std::cerr << "Error: --adb mode requires scrcpy-server v" << xiascreen::kScrcpyServerVersion
                  << ". Run scripts/build-scrcpy-server.sh or pass --server-jar.\n";
        return 1;
    }

    AlwaysListenDaemon daemon(io, opts, *adb_exe, *server_jar, runtime_guard.os_name());

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
    std::shared_ptr<xiascreen::native::SdlNativeViewer> native_viewer;
    if (use_native_viewer) {
        xiascreen::native::HwDecPreference hw_pref = xiascreen::native::HwDecPreference::Auto;
        (void)xiascreen::native::parse_hwdec_preference(opts.hwdec, hw_pref);
        native_viewer = std::make_shared<xiascreen::native::SdlNativeViewer>(
            xiascreen::native::NativeViewerConfig{
                .hwdec = hw_pref,
                .vsync = opts.vsync,
                .show_hud = opts.show_hud,
                .wifi_buffer_ms = opts.wifi_buffer_ms,
                .title = "XiaScreen Native ADB (" + std::string(xiascreen::kAppVersion) + ")",
            },
            xiascreen::native::NativeControlCallbacks{
                .on_touch = [&daemon](const xiascreen::protocol::TouchEvent& ev) { daemon.post_touch(ev); },
                .on_scroll = [&daemon](const xiascreen::protocol::ScrollEvent& ev) { daemon.post_scroll(ev); },
                .on_back = [&daemon]() { daemon.post_back(); },
                .on_keycode = [&daemon](std::int32_t kc) { daemon.post_keycode(kc); },
                .on_rotate = [&daemon]() { daemon.post_rotate(); },
                .on_display_power = [&daemon](bool on) { daemon.post_display_power(on); },
                .on_switch_wifi = [&daemon]() { daemon.post_switch_wifi(); },
                .on_request_reset_video = [&daemon]() { daemon.post_request_reset_video(); },
            });
        daemon.set_native_sink(native_viewer);
        daemon.set_native_stats_reader([native_viewer]() { return native_viewer->latest_stats(); });
    }
#endif

    std::string start_err;
    if (!daemon.start(start_err)) {
        std::cerr << "Error: " << start_err << "\n";
        return 1;
    }

    asio::signal_set signals(io, SIGINT, SIGTERM);
    signals.async_wait([&](std::error_code, int) {
        std::cout << "\n[xiascreen] Shutting down cleanly...\n";
#ifdef XIASCREEN_HAS_NATIVE_VIEWER
        if (native_viewer) {
            native_viewer->request_quit();
        }
#endif
        daemon.stop();
        io.stop();
    });

    std::cout << "\n"
              << "========================================================\n"
              << "  " << xiascreen::kAppName << " v" << xiascreen::kAppVersion
              << " (" << xiascreen::kAppId << ")\n"
              << "  Mode       : Advanced ADB Compatibility (--adb)\n"
              << "  OS Runtime : " << runtime_guard.os_name()
              << " (high-res timer: " << (runtime_guard.high_res_timer_active() ? "ON" : "fallback") << ")\n"
              << "  PC Viewer  : " << (use_native_viewer ? "Native C++20 (SDL3 + FFmpeg)" : "Browser / OBS only") << "\n"
              << "  Connection : " << (opts.prefer_wireless ? "Paired Wireless ADB preferred, USB fallback" : "USB ADB preferred, Paired Wireless fallback") << "\n"
              << "  Preset     : " << opts.stream.preset << " (Wi-Fi buffer " << opts.wifi_buffer_ms << "ms)\n"
              << "  Browser UI : http://" << opts.host << ":" << daemon.bound_port() << "\n"
              << "  OBS Source : http://" << opts.host << ":" << daemon.bound_port() << "/obs\n"
              << "  Health API : http://" << opts.host << ":" << daemon.bound_port() << "/health\n"
              << "  Status API : http://127.0.0.1:" << daemon.status_bound_port()
              << "/status (phone reverse tcp:" << xiascreen::status::kCompanionStatusRemotePort << ")\n"
              << "========================================================\n"
              << std::flush;

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
    if (native_viewer) {
        std::jthread io_thread([&io]() { io.run(); });
        std::string viewer_err;
        const bool ok = native_viewer->run(viewer_err);
        if (!ok) {
            std::cerr << "[xiascreen-native] Native window unavailable (" << viewer_err << ")";
            if (opts.viewer_mode == ViewerMode::Auto) {
                std::cerr << "; continuing in browser/OBS listener mode.\n";
                asio::post(io, [&daemon]() {
                    daemon.set_native_sink(nullptr);
                    daemon.set_native_stats_reader({});
                });
                io_thread.join();
                daemon.stop();
                return 0;
            }
            std::cerr << "\n";
            asio::post(io, [&daemon, &io]() {
                daemon.stop();
                io.stop();
            });
            io_thread.join();
            return 1;
        }

        asio::post(io, [&daemon, &io]() {
            daemon.stop();
            io.stop();
        });
        io_thread.join();
        return 0;
    }
#endif

    io.run();
    daemon.stop();
    return 0;
}
