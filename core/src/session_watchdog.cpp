#include "xiascreen/watchdog/session_watchdog.hpp"

#include <algorithm>

namespace works::dreamteam::xiascreen::watchdog {

std::string_view to_string(SessionState state) noexcept {
    switch (state) {
        case SessionState::Idle:
            return "idle";
        case SessionState::Connecting:
            return "connecting";
        case SessionState::Streaming:
            return "streaming";
        case SessionState::Reconnecting:
            return "reconnecting";
    }
    return "unknown";
}

SessionWatchdog::SessionWatchdog(WatchdogConfig config)
    : config_(config), current_backoff_(config.initial_backoff) {}

WatchdogAction SessionWatchdog::on_device_attached(
    std::string_view serial,
    std::chrono::steady_clock::time_point now) {
    if (serial.empty()) {
        return WatchdogAction::None;
    }

    if (device_present_ && active_serial_ == serial &&
        (state_ == SessionState::Connecting || state_ == SessionState::Streaming)) {
        return WatchdogAction::None;
    }

    active_serial_.assign(serial);
    device_present_ = true;
    reconnect_attempts_ = 0;
    current_backoff_ = config_.initial_backoff;
    state_ = SessionState::Connecting;
    state_entered_at_ = now;
    last_activity_at_ = now;
    return WatchdogAction::StartSession;
}

WatchdogAction SessionWatchdog::on_device_detached(
    std::string_view serial,
    std::chrono::steady_clock::time_point now) {
    if (!device_present_ || active_serial_ != serial) {
        return WatchdogAction::None;
    }

    device_present_ = false;
    active_serial_.clear();
    reconnect_attempts_ = 0;
    current_backoff_ = config_.initial_backoff;
    state_ = SessionState::Idle;
    state_entered_at_ = now;
    last_activity_at_ = now;
    return WatchdogAction::StopSession;
}

void SessionWatchdog::on_stream_started(std::chrono::steady_clock::time_point now) {
    if (!device_present_) {
        return;
    }
    state_ = SessionState::Streaming;
    reconnect_attempts_ = 0;
    current_backoff_ = config_.initial_backoff;
    state_entered_at_ = now;
    last_activity_at_ = now;
}

void SessionWatchdog::on_frame_received(std::chrono::steady_clock::time_point now) {
    if (state_ == SessionState::Streaming || state_ == SessionState::Connecting) {
        last_activity_at_ = now;
    }
}

void SessionWatchdog::schedule_reconnect(std::chrono::steady_clock::time_point now) {
    state_ = SessionState::Reconnecting;
    state_entered_at_ = now;
    ++reconnect_attempts_;
    next_retry_at_ = now + current_backoff_;
    const auto doubled = current_backoff_ * 2;
    current_backoff_ = std::min(doubled, config_.max_backoff);
}

WatchdogAction SessionWatchdog::on_stream_error(std::chrono::steady_clock::time_point now) {
    if (!device_present_) {
        state_ = SessionState::Idle;
        return WatchdogAction::StopSession;
    }

    schedule_reconnect(now);
    return WatchdogAction::StopSession;
}

WatchdogAction SessionWatchdog::tick(std::chrono::steady_clock::time_point now) {
    if (!device_present_) {
        return WatchdogAction::None;
    }

    if (state_ == SessionState::Connecting) {
        if (now - state_entered_at_ >= config_.connect_timeout) {
            schedule_reconnect(now);
            return WatchdogAction::StopSession;
        }
        return WatchdogAction::None;
    }

    if (state_ == SessionState::Streaming) {
        if (now - last_activity_at_ >= config_.stale_stream_timeout) {
            schedule_reconnect(now);
            return WatchdogAction::StopSession;
        }
        return WatchdogAction::None;
    }

    if (state_ == SessionState::Reconnecting && now >= next_retry_at_) {
        state_ = SessionState::Connecting;
        state_entered_at_ = now;
        last_activity_at_ = now;
        return WatchdogAction::RestartSession;
    }

    return WatchdogAction::None;
}

} // namespace works::dreamteam::xiascreen::watchdog
