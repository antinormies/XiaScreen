#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <chrono>

namespace works::dreamteam::xiascreen::platform {
namespace {

TEST(PlatformTimingTest, HighResTimerWakesWithout15msJudder) {
    PlatformRuntimeGuard guard;
    EXPECT_FALSE(guard.os_name().empty());
    EXPECT_TRUE(guard.high_res_timer_active());

    const auto t0 = std::chrono::steady_clock::now();
    sleep_precise(std::chrono::milliseconds{2});
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

    EXPECT_GE(elapsed_ms, 1);
    EXPECT_LT(elapsed_ms, 14);
}

TEST(PlatformTimingTest, DefaultConfigDirContainsUnifiedAppId) {
    const auto dir = default_config_dir();
    EXPECT_NE(dir.string().find("works.dreamteam.xiascreen"), std::string::npos);
}

} // namespace
} // namespace works::dreamteam::xiascreen::platform
