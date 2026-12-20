#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace works::dreamteam::xiascreen::watchdog {

enum class SessionState : std::uint8_t {
    Idle,
    Connecting,
    Streaming,
    Reconnecting,
};

enum class WatchdogAction : std::uint8_t {
    None,
    StartSession,
    RestartSession,
    StopSession,
};

struct WatchdogConfig {
    std::chrono::milliseconds heartbeat_interval{250};
    std::chrono::milliseconds connect_timeout{3000};
    std::chrono::milliseconds initial_backoff{150};
    std::chrono::milliseconds max_backoff{1500};
    std::chrono::milliseconds stale_stream_timeout{5000};
};

[[nodiscard]] std::string_view to_string(SessionState state) noexcept;

// Deterministic, pure state machine controlling plug-and-play attach & <500 ms USB recovery.
class SessionWatchdog {
public:
    explicit SessionWatchdog(WatchdogConfig config = {});

    [[nodiscard]] WatchdogAction on_device_attached(
        std::string_view serial,
        std::chrono::steady_clock::time_point now);

    [[nodiscard]] WatchdogAction on_device_detached(
        std::string_view serial,
        std::chrono::steady_clock::time_point now);

    void on_stream_started(std::chrono::steady_clock::time_point now);
    void on_frame_received(std::chrono::steady_clock::time_point now);

    [[nodiscard]] WatchdogAction on_stream_error(std::chrono::steady_clock::time_point now);
    [[nodiscard]] WatchdogAction tick(std::chrono::steady_clock::time_point now);

    [[nodiscard]] SessionState state() const noexcept { return state_; }
    [[nodiscard]] const std::string& active_serial() const noexcept { return active_serial_; }
    [[nodiscard]] std::uint32_t reconnect_attempts() const noexcept { return reconnect_attempts_; }
    [[nodiscard]] std::chrono::milliseconds current_backoff() const noexcept { return current_backoff_; }

private:
    void schedule_reconnect(std::chrono::steady_clock::time_point now);

    WatchdogConfig config_;
    SessionState state_ = SessionState::Idle;
    std::string active_serial_;
    bool device_present_ = false;
    std::uint32_t reconnect_attempts_ = 0;
    std::chrono::milliseconds current_backoff_;
    std::chrono::steady_clock::time_point state_entered_at_{};
    std::chrono::steady_clock::time_point last_activity_at_{};
    std::chrono::steady_clock::time_point next_retry_at_{};
};

} // namespace works::dreamteam::xiascreen::watchdog
