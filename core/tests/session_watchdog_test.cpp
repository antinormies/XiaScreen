#include "xiascreen/watchdog/session_watchdog.hpp"

#include <gtest/gtest.h>

namespace works::dreamteam::xiascreen::watchdog {
namespace {

using namespace std::chrono_literals;

TEST(SessionWatchdogTest, AttachStartsSessionAndUnplugReplugRecoversCleanly) {
    SessionWatchdog watchdog;
    const auto t0 = std::chrono::steady_clock::time_point{};

    EXPECT_EQ(watchdog.state(), SessionState::Idle);
    EXPECT_EQ(watchdog.on_device_attached("DEV001", t0), WatchdogAction::StartSession);
    EXPECT_EQ(watchdog.state(), SessionState::Connecting);

    // Duplicate attach for same serial while active is a no-op
    EXPECT_EQ(watchdog.on_device_attached("DEV001", t0 + 100ms), WatchdogAction::None);

    watchdog.on_stream_started(t0 + 400ms);
    EXPECT_EQ(watchdog.state(), SessionState::Streaming);

    // Unplug stops cleanly to Idle
    EXPECT_EQ(watchdog.on_device_detached("DEV001", t0 + 1000ms), WatchdogAction::StopSession);
    EXPECT_EQ(watchdog.state(), SessionState::Idle);

    // Replug starts immediately
    EXPECT_EQ(watchdog.on_device_attached("DEV001", t0 + 1500ms), WatchdogAction::StartSession);
    EXPECT_EQ(watchdog.state(), SessionState::Connecting);
}

TEST(SessionWatchdogTest, StreamErrorTriggersBoundedExponentialBackoffAndResetsOnSuccess) {
    SessionWatchdog watchdog(WatchdogConfig{
        .heartbeat_interval = 250ms,
        .connect_timeout = 3000ms,
        .initial_backoff = 150ms,
        .max_backoff = 600ms,
        .stale_stream_timeout = 5000ms,
    });
    const auto t0 = std::chrono::steady_clock::time_point{};

    EXPECT_EQ(watchdog.on_device_attached("DEV001", t0), WatchdogAction::StartSession);
    watchdog.on_stream_started(t0 + 200ms);

    // First failure schedules retry in 150ms
    EXPECT_EQ(watchdog.on_stream_error(t0 + 500ms), WatchdogAction::StopSession);
    EXPECT_EQ(watchdog.state(), SessionState::Reconnecting);
    EXPECT_EQ(watchdog.reconnect_attempts(), 1U);
    EXPECT_EQ(watchdog.tick(t0 + 600ms), WatchdogAction::None);
    EXPECT_EQ(watchdog.tick(t0 + 650ms), WatchdogAction::RestartSession);
    EXPECT_EQ(watchdog.state(), SessionState::Connecting);

    // Second failure doubles backoff to 300ms
    EXPECT_EQ(watchdog.on_stream_error(t0 + 700ms), WatchdogAction::StopSession);
    EXPECT_EQ(watchdog.reconnect_attempts(), 2U);
    EXPECT_EQ(watchdog.tick(t0 + 950ms), WatchdogAction::None);
    EXPECT_EQ(watchdog.tick(t0 + 1000ms), WatchdogAction::RestartSession);

    // Recovery resets backoff and counter
    watchdog.on_stream_started(t0 + 1100ms);
    EXPECT_EQ(watchdog.reconnect_attempts(), 0U);
    EXPECT_EQ(watchdog.current_backoff(), 150ms);
}

TEST(SessionWatchdogTest, StaleStreamTriggersAutomaticReconnect) {
    SessionWatchdog watchdog;
    const auto t0 = std::chrono::steady_clock::time_point{};

    EXPECT_EQ(watchdog.on_device_attached("DEV001", t0), WatchdogAction::StartSession);
    watchdog.on_stream_started(t0 + 200ms);
    watchdog.on_frame_received(t0 + 1000ms);

    EXPECT_EQ(watchdog.tick(t0 + 5500ms), WatchdogAction::None);
    EXPECT_EQ(watchdog.tick(t0 + 6000ms), WatchdogAction::StopSession);
    EXPECT_EQ(watchdog.state(), SessionState::Reconnecting);
    EXPECT_EQ(watchdog.tick(t0 + 6150ms), WatchdogAction::RestartSession);
}

} // namespace
} // namespace works::dreamteam::xiascreen::watchdog
