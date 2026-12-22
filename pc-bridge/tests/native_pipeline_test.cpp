#include "native/latest_frame_mailbox.hpp"
#include "native/native_media_sink.hpp"
#include "native/native_stats.hpp"
#include "native/sidebar_state.hpp"
#include "native/video_config_merger.hpp"
#include "native/viewport_math.hpp"
#include "native/wifi_frame_pacer.hpp"
#include "net/http_ws_server.hpp"
#include "session/scrcpy_session.hpp"
#include "session/stream_options.hpp"

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
#include "native/ffmpeg_decoders.hpp"
extern "C" {
#include <libavutil/channel_layout.h>
}
#endif

#include <gtest/gtest.h>

#include <asio.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace xiascreen = works::dreamteam::xiascreen;
namespace native = works::dreamteam::xiascreen::native;
namespace protocol = works::dreamteam::xiascreen::protocol;

namespace {

[[nodiscard]] std::vector<std::byte> bytes_from(std::initializer_list<std::uint8_t> vals) {
    std::vector<std::byte> out;
    out.reserve(vals.size());
    for (const auto v : vals) {
        out.push_back(static_cast<std::byte>(v));
    }
    return out;
}

class RecordingNativeSink final : public native::NativeMediaSink {
public:
    void on_session_status(
        std::string_view state,
        std::string_view device_name,
        std::string_view transport,
        std::string_view message) override {
        std::lock_guard<std::mutex> lock(mu_);
        last_state_ = std::string(state);
        last_device_ = std::string(device_name);
        last_transport_ = std::string(transport);
        last_message_ = std::string(message);
    }

    void on_video_format(protocol::CodecId codec, std::uint32_t width, std::uint32_t height) override {
        std::lock_guard<std::mutex> lock(mu_);
        video_codec_ = codec;
        width_ = width;
        height_ = height;
    }

    void on_video_packet(const protocol::MediaPacketHeader& header, std::span<const std::byte> payload) override {
        std::lock_guard<std::mutex> lock(mu_);
        ++video_packets_;
        video_bytes_ += payload.size();
        if (header.is_config) {
            ++video_config_packets_;
        }
        if (header.is_keyframe) {
            ++video_keyframes_;
        }
    }

    void on_audio_codec(protocol::CodecId codec) override {
        std::lock_guard<std::mutex> lock(mu_);
        audio_codec_ = codec;
    }

    void on_audio_packet(const protocol::MediaPacketHeader& header, std::span<const std::byte> payload) override {
        std::lock_guard<std::mutex> lock(mu_);
        ++audio_packets_;
        audio_bytes_ += payload.size();
        if (header.is_config) {
            ++audio_config_packets_;
        }
    }

    void on_stream_reset() override {
        std::lock_guard<std::mutex> lock(mu_);
        ++resets_;
    }

    std::mutex mu_;
    std::string last_state_;
    std::string last_device_;
    std::string last_transport_;
    std::string last_message_;
    protocol::CodecId video_codec_ = protocol::CodecId::Disabled;
    protocol::CodecId audio_codec_ = protocol::CodecId::Disabled;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    int video_packets_ = 0;
    int video_config_packets_ = 0;
    int video_keyframes_ = 0;
    std::size_t video_bytes_ = 0;
    int audio_packets_ = 0;
    int audio_config_packets_ = 0;
    std::size_t audio_bytes_ = 0;
    int resets_ = 0;
};

} // namespace

TEST(NativePipelineTest, VideoConfigMergerPrependsConfigAndGatesDeltasUntilKeyframe) {
    native::VideoConfigMerger merger;
    std::vector<std::byte> out;

    const auto cfg = bytes_from({0x00, 0x00, 0x00, 0x01, 0x67, 0x42});
    const auto delta = bytes_from({0x00, 0x00, 0x00, 0x01, 0x41, 0x99});
    const auto key = bytes_from({0x00, 0x00, 0x00, 0x01, 0x65, 0x88});

    EXPECT_TRUE(merger.awaiting_keyframe());
    EXPECT_FALSE(merger.prepare(true, false, cfg, out));
    EXPECT_TRUE(merger.has_config());

    // Delta before first keyframe must be dropped cleanly.
    EXPECT_FALSE(merger.prepare(false, false, delta, out));

    // Keyframe receives prepended SPS/PPS config.
    ASSERT_TRUE(merger.prepare(false, true, key, out));
    EXPECT_FALSE(merger.awaiting_keyframe());
    EXPECT_EQ(out.size(), cfg.size() + key.size());
    EXPECT_EQ(std::memcmp(out.data(), cfg.data(), cfg.size()), 0);
    EXPECT_EQ(std::memcmp(out.data() + cfg.size(), key.data(), key.size()), 0);

    // Subsequent delta passes through verbatim without duplicating config.
    ASSERT_TRUE(merger.prepare(false, false, delta, out));
    EXPECT_EQ(out.size(), delta.size());
    EXPECT_EQ(std::memcmp(out.data(), delta.data(), delta.size()), 0);

    // Overflow recovery gates deltas again while preserving cached config.
    merger.require_keyframe();
    EXPECT_TRUE(merger.awaiting_keyframe());
    EXPECT_FALSE(merger.prepare(false, false, delta, out));
    ASSERT_TRUE(merger.prepare(false, true, key, out));
    EXPECT_EQ(out.size(), cfg.size() + key.size());
}

TEST(NativePipelineTest, LatestFrameMailboxOverwritesStaleFramesAndTracksSkips) {
    native::LatestFrameMailbox<int> mailbox;
    EXPECT_FALSE(mailbox.has_frame());

    EXPECT_FALSE(mailbox.push(1));
    EXPECT_TRUE(mailbox.push(2));
    EXPECT_TRUE(mailbox.push(3));
    EXPECT_EQ(mailbox.skipped_count(), 2U);

    int taken = 0;
    ASSERT_TRUE(mailbox.try_take(taken));
    EXPECT_EQ(taken, 3);
    EXPECT_FALSE(mailbox.try_take(taken));

    EXPECT_FALSE(mailbox.push(4));
    mailbox.clear();
    EXPECT_FALSE(mailbox.has_frame());
}

TEST(NativePipelineTest, WifiFramePacerUsbModePreservesSingleSlotImmediateBehavior) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::time_point{std::chrono::seconds{10}};

    native::WifiFramePacer<int, Clock> pacer(native::WifiPacerConfig{.target_delay_ms = 60U});
    EXPECT_FALSE(pacer.is_smoothing_active());

    // Default (USB) mode must overwrite unconsumed frames with zero buffering delay.
    EXPECT_EQ(pacer.push(1, 0, t0), 0U);
    EXPECT_EQ(pacer.push(2, 16667, t0 + std::chrono::milliseconds{2}), 1U);
    EXPECT_EQ(pacer.push(3, 33333, t0 + std::chrono::milliseconds{4}), 1U);
    EXPECT_EQ(pacer.size(), 1U);
    EXPECT_EQ(pacer.skipped_count(), 2U);

    const auto due = pacer.next_present_time();
    ASSERT_TRUE(due.has_value());
    EXPECT_EQ(*due, t0 + std::chrono::milliseconds{4});

    int frame = 0;
    ASSERT_TRUE(pacer.try_pop_ready(t0 + std::chrono::milliseconds{4}, frame));
    EXPECT_EQ(frame, 3);
    EXPECT_TRUE(pacer.empty());

    // Wi-Fi mode with target_delay_ms = 0 must also stay in single-slot immediate mode.
    pacer.set_config(native::WifiPacerConfig{.target_delay_ms = 0U});
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);
    EXPECT_FALSE(pacer.is_smoothing_active());
    EXPECT_EQ(pacer.push(10, 50000, t0 + std::chrono::milliseconds{20}), 0U);
    EXPECT_EQ(pacer.push(11, 66667, t0 + std::chrono::milliseconds{21}), 1U);
    ASSERT_TRUE(pacer.try_pop_ready(t0 + std::chrono::milliseconds{21}, frame));
    EXPECT_EQ(frame, 11);
}

TEST(NativePipelineTest, WifiFramePacerAbsorbsWifiBurstWithoutDroppingOrDoublePresenting) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::time_point{std::chrono::seconds{100}};

    native::WifiFramePacer<int, Clock> pacer(native::WifiPacerConfig{.target_delay_ms = 60U});
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);
    EXPECT_TRUE(pacer.is_smoothing_active());

    // Frame 0 arrives cleanly and presents immediately on startup.
    EXPECT_EQ(pacer.push(0, 0, t0), 0U);
    int out = -1;
    ASSERT_TRUE(pacer.try_pop_ready(t0, out));
    EXPECT_EQ(out, 0);

    // Simulate a 45 ms Wi-Fi stall followed by 3 frames arriving back-to-back in 4 ms.
    EXPECT_EQ(pacer.push(1, 16667, t0 + std::chrono::milliseconds{61}), 0U);
    EXPECT_EQ(pacer.push(2, 33333, t0 + std::chrono::milliseconds{63}), 0U);
    EXPECT_EQ(pacer.push(3, 50000, t0 + std::chrono::milliseconds{65}), 0U);
    EXPECT_EQ(pacer.skipped_count(), 0U);
    EXPECT_EQ(pacer.size(), 3U);

    // Frame 1 is not yet due at t0 + 65 ms (due at t0 + 76.667 ms).
    EXPECT_FALSE(pacer.try_pop_ready(t0 + std::chrono::milliseconds{65}, out));

    const auto ms_between = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };

    const auto due1 = pacer.next_present_time();
    ASSERT_TRUE(due1.has_value());
    EXPECT_NEAR(ms_between(t0, *due1), 76.667, 0.1);
    ASSERT_TRUE(pacer.try_pop_ready(*due1, out));
    EXPECT_EQ(out, 1);

    const auto due2 = pacer.next_present_time();
    ASSERT_TRUE(due2.has_value());
    EXPECT_NEAR(ms_between(*due1, *due2), 16.666, 0.1);
    ASSERT_TRUE(pacer.try_pop_ready(*due2, out));
    EXPECT_EQ(out, 2);

    const auto due3 = pacer.next_present_time();
    ASSERT_TRUE(due3.has_value());
    EXPECT_NEAR(ms_between(*due2, *due3), 16.667, 0.1);
    ASSERT_TRUE(pacer.try_pop_ready(*due3, out));
    EXPECT_EQ(out, 3);
    EXPECT_TRUE(pacer.empty());
}

TEST(NativePipelineTest, WifiFramePacerBoundsOverflowAndDrainsLateBurstSmoothly) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::time_point{std::chrono::seconds{200}};

    native::WifiFramePacer<int, Clock> pacer(native::WifiPacerConfig{
        .target_delay_ms = 50U,
        .max_buffered_frames = 6U,
    });
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);

    // Anchor and present frame 0.
    EXPECT_EQ(pacer.push(0, 0, t0), 0U);
    int out = -1;
    ASSERT_TRUE(pacer.try_pop_ready(t0, out));
    EXPECT_EQ(out, 0);

    // Push 10 late frames after a 250 ms Wi-Fi stall; cap at 6 must drop oldest 4 honestly.
    std::size_t dropped_total = 0;
    for (int i = 1; i <= 10; ++i) {
        const auto arr = t0 + std::chrono::milliseconds{250 + i};
        dropped_total += pacer.push(i, static_cast<std::int64_t>(i) * 16667LL, arr);
    }
    EXPECT_EQ(dropped_total, 4U);
    EXPECT_EQ(pacer.skipped_count(), 4U);
    EXPECT_EQ(pacer.size(), 6U);

    // Drain remaining 6 real frames (ids 5..10); never fake extra frames and pace without 0ms dump.
    auto cursor = t0 + std::chrono::milliseconds{260};
    std::vector<int> presented;
    std::vector<double> gaps_ms;
    auto prev_t = t0;
    bool have_prev = false;
    while (!pacer.empty()) {
        const auto due = pacer.next_present_time();
        ASSERT_TRUE(due.has_value());
        if (*due > cursor) {
            cursor = *due;
        }
        ASSERT_TRUE(pacer.try_pop_ready(cursor, out));
        presented.push_back(out);
        if (have_prev) {
            gaps_ms.push_back(std::chrono::duration<double, std::milli>(cursor - prev_t).count());
        }
        prev_t = cursor;
        have_prev = true;
    }
    ASSERT_EQ(presented.size(), 6U);
    EXPECT_EQ(presented.front(), 5);
    EXPECT_EQ(presented.back(), 10);
    for (const double gap : gaps_ms) {
        EXPECT_GE(gap, 4.9);
    }
    EXPECT_FALSE(pacer.try_pop_ready(cursor + std::chrono::seconds{1}, out));
}

TEST(NativePipelineTest, WifiFramePacerHandlesIdleWakeupResetAndWifiToUsbSwitch) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::time_point{std::chrono::seconds{300}};

    native::WifiFramePacer<int, Clock> pacer(native::WifiPacerConfig{.target_delay_ms = 60U});
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);

    // Present frame 0, then simulate a 2-second static-screen idle pause.
    EXPECT_EQ(pacer.push(0, 0, t0), 0U);
    int out = -1;
    ASSERT_TRUE(pacer.try_pop_ready(t0, out));

    const auto wake_t = t0 + std::chrono::seconds{2};
    EXPECT_EQ(pacer.push(1, 2000000, wake_t), 0U);
    // Single frame after idle pause should present immediately for snappy tap latency.
    ASSERT_TRUE(pacer.try_pop_ready(wake_t, out));
    EXPECT_EQ(out, 1);

    // Switching from Wi-Fi back to USB shrinks multi-frame queue to newest frame and reports drops.
    EXPECT_EQ(pacer.push(2, 2016667, wake_t + std::chrono::milliseconds{17}), 0U);
    EXPECT_EQ(pacer.push(3, 2033333, wake_t + std::chrono::milliseconds{33}), 0U);
    EXPECT_EQ(pacer.push(4, 2050000, wake_t + std::chrono::milliseconds{50}), 0U);
    EXPECT_EQ(pacer.size(), 3U);

    EXPECT_EQ(pacer.set_wifi_smoothing(false), 2U);
    EXPECT_FALSE(pacer.is_smoothing_active());
    EXPECT_EQ(pacer.size(), 1U);
    ASSERT_TRUE(pacer.try_pop_ready(wake_t + std::chrono::milliseconds{50}, out));
    EXPECT_EQ(out, 4);

    // Stream reset clears queued frames cleanly.
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);
    EXPECT_EQ(pacer.push(5, 2100000, wake_t + std::chrono::milliseconds{100}), 0U);
    pacer.clear();
    EXPECT_TRUE(pacer.empty());
    EXPECT_FALSE(pacer.next_present_time().has_value());
}

TEST(NativePipelineTest, WifiFramePacerCapsLocalDwellUnderClockShift) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::time_point{std::chrono::seconds{400}};

    native::WifiFramePacer<int, Clock> pacer(native::WifiPacerConfig{
        .target_delay_ms = 60U,
        .clock_window = std::chrono::milliseconds{2500},
        .max_local_dwell_headroom = std::chrono::milliseconds{30},
    });
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);

    EXPECT_EQ(pacer.push(0, 0, t0), 0U);
    int out = -1;
    ASSERT_TRUE(pacer.try_pop_ready(t0, out));

    // Even if encoder PTS jumps forward slightly faster than wall clock (e.g., +200ms within threshold),
    // local dwell must remain strictly bounded to target_delay_ms + max_local_dwell_headroom (90 ms).
    const auto arr = t0 + std::chrono::milliseconds{20};
    EXPECT_EQ(pacer.push(1, 250000, arr), 0U);
    const auto due = pacer.next_present_time();
    ASSERT_TRUE(due.has_value());
    const double dwell_ms = std::chrono::duration<double, std::milli>(*due - arr).count();
    EXPECT_LE(dwell_ms, 90.01);
}

TEST(NativePipelineTest, WifiFramePacerRealisticBurstReplayEliminatesMailboxDrops) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::time_point{std::chrono::seconds{500}};

    // 120 frames at 60 Hz (PTS step 16667 us). Every 10th frame stalls 45 ms on Wi-Fi,
    // causing 3 frames to arrive back-to-back within 4 ms.
    struct Arrival {
        int id;
        std::int64_t pts_us;
        Clock::time_point arr;
    };
    std::vector<Arrival> stream;
    stream.reserve(120U);
    for (int i = 0; i < 120; ++i) {
        const std::int64_t pts_us = static_cast<std::int64_t>(i) * 16667LL;
        std::int64_t arr_us = pts_us;
        const int mod = i % 10;
        if (i >= 10 && mod == 0) {
            arr_us = pts_us + 45000LL;
        } else if (i >= 10 && mod == 1) {
            arr_us = pts_us + 30000LL; // arrives 1.7 ms after frame i-1
        } else if (i >= 10 && mod == 2) {
            arr_us = pts_us + 15000LL; // arrives 1.7 ms after frame i-1
        }
        stream.push_back(Arrival{
            .id = i,
            .pts_us = pts_us,
            .arr = t0 + std::chrono::microseconds{arr_us},
        });
    }

    native::WifiFramePacer<int, Clock> pacer(native::WifiPacerConfig{.target_delay_ms = 60U});
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);

    std::vector<int> presented;
    std::vector<Clock::time_point> present_times;
    auto drain_until = [&](Clock::time_point limit) {
        for (;;) {
            const auto due = pacer.next_present_time();
            if (!due.has_value() || *due > limit) {
                break;
            }
            int out = -1;
            ASSERT_TRUE(pacer.try_pop_ready(*due, out));
            presented.push_back(out);
            present_times.push_back(*due);
        }
    };

    std::size_t dropped = 0;
    for (const auto& f : stream) {
        drain_until(f.arr);
        dropped += pacer.push(f.id, f.pts_us, f.arr);
    }
    drain_until(stream.back().arr + std::chrono::seconds{1});

    EXPECT_EQ(dropped, 0U);
    EXPECT_EQ(pacer.skipped_count(), 0U);
    ASSERT_EQ(presented.size(), 120U);
    for (int i = 0; i < 120; ++i) {
        EXPECT_EQ(presented[static_cast<std::size_t>(i)], i);
    }
    // After initial startup fill (frame 1 -> 2), all consecutive gaps must remain tightly paced around 16.67 ms.
    for (std::size_t i = 2; i < present_times.size(); ++i) {
        const double gap_ms =
            std::chrono::duration<double, std::milli>(present_times[i] - present_times[i - 1U]).count();
        EXPECT_GE(gap_ms, 14.0);
        EXPECT_LE(gap_ms, 20.0);
    }
}

TEST(NativePipelineTest, WifiFramePacerConcurrentProducerConsumerPreservesOrderAndBounds) {
    native::WifiFramePacer<int> pacer(native::WifiPacerConfig{
        .target_delay_ms = 20U,
        .max_buffered_frames = 8U,
    });
    EXPECT_EQ(pacer.set_wifi_smoothing(true), 0U);

    constexpr int kTotalFrames = 60;
    std::atomic<bool> producer_done{false};
    std::atomic<std::size_t> total_dropped{0};

    std::jthread producer([&]() {
        for (int i = 0; i < kTotalFrames; ++i) {
            const auto dropped = pacer.push(i, static_cast<std::int64_t>(i) * 4000LL);
            total_dropped.fetch_add(dropped, std::memory_order_relaxed);
            if ((i % 4) != 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::vector<int> consumed;
    consumed.reserve(kTotalFrames);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (std::chrono::steady_clock::now() < deadline) {
        int out = -1;
        if (pacer.try_pop_ready(std::chrono::steady_clock::now(), out)) {
            consumed.push_back(out);
            continue;
        }
        if (producer_done.load(std::memory_order_acquire) && pacer.empty()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    producer.join();

    EXPECT_EQ(consumed.size() + total_dropped.load(std::memory_order_relaxed), static_cast<std::size_t>(kTotalFrames));
    EXPECT_EQ(pacer.skipped_count(), total_dropped.load(std::memory_order_relaxed));
    EXPECT_GT(consumed.size(), 0U);
    for (std::size_t i = 1; i < consumed.size(); ++i) {
        EXPECT_GT(consumed[i], consumed[i - 1U]);
    }
}

TEST(NativePipelineTest, ScrcpyLaunchCommandOmitsMaxFpsWhenUncappedAndPreservesGamingDefaults) {
    const xiascreen::session::StreamOptions options;
    const auto gaming = options.config_for("USB123");
    const std::string gaming_cmd = xiascreen::session::build_scrcpy_server_command(gaming, "01234567");
    EXPECT_NE(gaming_cmd.find("video_codec=h264"), std::string::npos);
    EXPECT_NE(gaming_cmd.find("max_size=1920"), std::string::npos);
    EXPECT_NE(gaming_cmd.find("max_fps=60"), std::string::npos);
    EXPECT_NE(gaming_cmd.find("video_bit_rate=12000000"), std::string::npos);
    EXPECT_NE(gaming_cmd.find("video_codec_options=i-frame-interval=2,max-bframes=0"), std::string::npos);

    const auto wireless = options.config_for("adb-USB123-abc._adb-tls-connect._tcp");
    const std::string wireless_cmd = xiascreen::session::build_scrcpy_server_command(wireless, "89abcdef");
    EXPECT_NE(wireless_cmd.find("video_codec=h265"), std::string::npos);
    EXPECT_NE(wireless_cmd.find("downsize_on_error=false"), std::string::npos);
    EXPECT_NE(wireless_cmd.find("max_size=0"), std::string::npos);
    EXPECT_EQ(wireless_cmd.find("max_fps="), std::string::npos);
    EXPECT_NE(wireless_cmd.find("video_bit_rate=1600000"), std::string::npos);
    EXPECT_NE(wireless_cmd.find("audio=true"), std::string::npos);
    EXPECT_NE(wireless_cmd.find("control=true"), std::string::npos);
    EXPECT_EQ(options.config_for("192.168.1.23:5555").video_codec, "h265");
    EXPECT_EQ(options.config_for("USB123").video_codec, "h264");
    EXPECT_EQ(options.config_for("USB123").video_bitrate_bps, 12000000U);
}

TEST(NativePipelineTest, AutomaticWifiRetriesAtFullSizeBeforeAllowingEncoderDownsizing) {
    xiascreen::session::StreamOptions options;
    constexpr std::string_view wifi = "adb-ABC-123._adb-tls-connect._tcp";
    const auto retry = options.config_for(wifi, true);
    EXPECT_TRUE(retry.downsize_on_error);
    EXPECT_EQ(retry.max_size, 0U);
    EXPECT_EQ(retry.video_codec, "h264");
    EXPECT_TRUE(options.config_for("USB").downsize_on_error);
    options.video_codec = "h265";
    EXPECT_TRUE(options.config_for(wifi).downsize_on_error);
    EXPECT_EQ(options.config_for(wifi, true).video_codec, "h265");
    options.video_codec.reset();
    options.preset = "wireless";
    EXPECT_TRUE(options.config_for(wifi).downsize_on_error);
}

TEST(NativePipelineTest, ExplicitSettingsSurviveUsbAndWifiSwitches) {
    xiascreen::session::StreamOptions options;
    options.video_codec = "h264";
    options.video_bitrate_bps = 7500000U;
    options.max_size = 1280U;
    options.max_fps = 0U;
    options.enable_audio = false;
    options.virtual_display = "1920x1080";
    for (const auto serial : {"USB123", "192.168.1.23:5555", "USB123"}) {
        const auto config = options.config_for(serial);
        EXPECT_EQ(config.video_codec, "h264");
        EXPECT_EQ(config.video_bitrate_bps, 7500000U);
        EXPECT_EQ(config.max_size, 1280U);
        EXPECT_EQ(config.max_fps, 0U);
        EXPECT_FALSE(config.enable_audio);
        EXPECT_EQ(config.virtual_display, "1920x1080");
    }
}

TEST(NativePipelineTest, ExplicitPresetsOverrideAutomaticTransportDefaults) {
    xiascreen::session::StreamOptions options;
    constexpr std::string_view wifi = "192.168.1.23:5555";
    EXPECT_EQ(options.preset_for("ABC"), "gaming");
    EXPECT_EQ(options.preset_for(wifi), "wireless");
    EXPECT_EQ(options.config_for(wifi, true).video_codec, "h264");
    options.preset = "gaming";
    EXPECT_EQ(options.config_for(wifi).max_fps, 60U);
    EXPECT_EQ(options.config_for(wifi).video_bitrate_bps, 12000000U);
    options.preset = "quality";
    EXPECT_EQ(options.config_for(wifi).video_bitrate_bps, 16000000U);
    EXPECT_EQ(options.config_for("ABC").max_size, 0U);
    options.preset = "wireless";
    EXPECT_EQ(options.config_for("ABC", true).video_codec, "h265");
    EXPECT_EQ(options.config_for("ABC").video_bitrate_bps, 1600000U);
}

TEST(NativePipelineTest, NativeStatsTrackerComputesMonotonicRatesAndResetsCleanly) {
    using Clock = native::NativeStatsTracker::Clock;
    const auto t0 = Clock::time_point{};
    native::NativeStatsTracker tracker(t0);

    const auto empty = tracker.sample(t0 + std::chrono::seconds{1});
    EXPECT_FALSE(empty.has_ingress_rate);
    EXPECT_FALSE(empty.has_display_rate);

    for (int i = 0; i < 60; ++i) {
        tracker.record_ingress_video(25000U); // 1.5 MB/s = 12 Mbps
        tracker.record_decoded_frame(2500U);  // 2.5 ms decode time
        tracker.record_displayed_frame(1920U, 1080U);
    }
    tracker.record_skipped_frame();
    tracker.set_decoder_backend("vaapi");
    tracker.set_video_codec("h264");
    tracker.set_audio_state(native::AudioOutputState::Playing);

    const auto snap = tracker.sample(t0 + std::chrono::seconds{2});
    EXPECT_TRUE(snap.has_ingress_rate);
    EXPECT_TRUE(snap.has_display_rate);
    EXPECT_EQ(snap.width, 1920U);
    EXPECT_EQ(snap.height, 1080U);
    EXPECT_NEAR(snap.ingress_fps, 60.0, 0.05);
    EXPECT_NEAR(snap.decoded_fps, 60.0, 0.05);
    EXPECT_NEAR(snap.displayed_fps, 60.0, 0.05);
    EXPECT_NEAR(snap.skipped_fps, 1.0, 0.05);
    EXPECT_NEAR(snap.incoming_mbps, 12.0, 0.05);
    EXPECT_NEAR(snap.avg_decode_ms, 2.5, 0.05);
    EXPECT_EQ(snap.decoder_backend, "vaapi");
    EXPECT_EQ(snap.audio_state, native::AudioOutputState::Playing);

    // Long suspension (> 4s) suppresses stale rates.
    tracker.record_ingress_video(50000U);
    const auto stale = tracker.sample(t0 + std::chrono::seconds{8});
    EXPECT_FALSE(stale.has_ingress_rate);

    // Reset clears accumulated stream measurements.
    tracker.reset_stream(t0 + std::chrono::seconds{9});
    const auto reset_snap = tracker.sample(t0 + std::chrono::seconds{10});
    EXPECT_FALSE(reset_snap.has_ingress_rate);
    EXPECT_FALSE(reset_snap.has_display_rate);
    EXPECT_EQ(reset_snap.width, 0U);
}

TEST(NativePipelineTest, ViewportMathComputesLetterboxAndMapsDeviceCoordinates) {
    // Portrait phone (1080x2400) inside landscape 1920x1080 window -> pillarboxed.
    const auto rect = native::compute_letterbox_rect(1920.0f, 1080.0f, 1080U, 2400U);
    EXPECT_NEAR(rect.h, 1080.0f, 0.01f);
    EXPECT_NEAR(rect.w, 486.0f, 0.01f);
    EXPECT_NEAR(rect.x, 717.0f, 0.01f);
    EXPECT_NEAR(rect.y, 0.0f, 0.01f);

    // Click in left pillarbox returns nullopt when unclamped.
    EXPECT_FALSE(native::map_window_to_device(100.0f, 540.0f, rect, 1080U, 2400U, false).has_value());
    // Clamped drag clamps cleanly to left edge x=0.
    const auto clamped = native::map_window_to_device(100.0f, 540.0f, rect, 1080U, 2400U, true);
    ASSERT_TRUE(clamped.has_value());
    EXPECT_EQ(clamped->x, 0);
    EXPECT_NEAR(clamped->y, 1200, 1);

    // Center of viewport maps to center of phone screen.
    const auto center = native::map_window_to_device(960.0f, 540.0f, rect, 1080U, 2400U, false);
    ASSERT_TRUE(center.has_value());
    EXPECT_NEAR(center->x, 540, 1);
    EXPECT_NEAR(center->y, 1200, 1);
}

TEST(NativePipelineTest, ScrcpySessionForwardsRawPacketsDirectlyToNativeSinkWithoutWsClients) {
    asio::io_context io;
    auto ws_server = std::make_shared<xiascreen::net::HttpWsServer>(
        io,
        "127.0.0.1",
        0U,
        xiascreen::net::HttpWsCallbacks{});
    std::string err;
    ASSERT_TRUE(ws_server->start(err)) << err;
    EXPECT_FALSE(ws_server->has_clients());

    auto sink = std::make_shared<RecordingNativeSink>();
    xiascreen::session::ScrcpyLaunchConfig cfg{};
    cfg.enable_audio = false;
    cfg.enable_control = false;

    auto session = std::make_shared<xiascreen::session::ScrcpySession>(
        io,
        "adb",
        "scrcpy-server",
        "FAKE_SERIAL",
        cfg,
        ws_server,
        xiascreen::session::SessionCallbacks{},
        sink);

    std::uint16_t local_port = 0;
    ASSERT_TRUE(session->start_loopback_listener(local_port, err)) << err;
    ASSERT_GT(local_port, 0U);

    std::jthread io_thread([&io]() { io.run(); });

    asio::io_context client_io;
    asio::ip::tcp::socket sock(client_io);
    sock.connect(asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), local_port));

    // Send 64-byte device name + 4-byte H264 codec header + 12-byte session meta + config + keyframe.
    std::vector<std::byte> wire;
    wire.resize(64U, std::byte{0});
    const char* name = "GamingPhone";
    std::memcpy(wire.data(), name, std::strlen(name));

    std::array<std::byte, 4> codec_hdr{};
    protocol::write_be32(codec_hdr, static_cast<std::uint32_t>(protocol::CodecId::H264));
    wire.insert(wire.end(), codec_hdr.begin(), codec_hdr.end());

    std::array<std::byte, 12> session_hdr{};
    protocol::write_be32(std::span<std::byte, 4>{session_hdr.data(), 4}, 0x80000000U);
    protocol::write_be32(std::span<std::byte, 4>{session_hdr.data() + 4, 4}, 1920U);
    protocol::write_be32(std::span<std::byte, 4>{session_hdr.data() + 8, 4}, 1080U);
    wire.insert(wire.end(), session_hdr.begin(), session_hdr.end());

    auto append_pkt = [&](std::uint64_t flags_and_pts, std::span<const std::byte> payload) {
        std::array<std::byte, 12> hdr{};
        protocol::write_be64(std::span<std::byte, 8>{hdr.data(), 8}, flags_and_pts);
        protocol::write_be32(std::span<std::byte, 4>{hdr.data() + 8, 4}, static_cast<std::uint32_t>(payload.size()));
        wire.insert(wire.end(), hdr.begin(), hdr.end());
        wire.insert(wire.end(), payload.begin(), payload.end());
    };

    const auto cfg_bytes = bytes_from({0, 0, 0, 1, 0x67, 0x42, 0xc0, 0x2a});
    const auto key_bytes = bytes_from({0, 0, 0, 1, 0x65, 0x11, 0x22, 0x33, 0x44});
    append_pkt(protocol::kPacketFlagConfig, cfg_bytes);
    append_pkt(protocol::kPacketFlagKeyFrame | 16667ULL, key_bytes);

    asio::write(sock, asio::buffer(wire));
    sock.close();

    // Wait briefly for Asio thread to demux.
    for (int i = 0; i < 50; ++i) {
        {
            std::lock_guard<std::mutex> lock(sink->mu_);
            if (sink->video_packets_ >= 2) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }

    session->stop();
    ws_server->stop();
    io.stop();
    io_thread.join();

    std::lock_guard<std::mutex> lock(sink->mu_);
    EXPECT_EQ(sink->video_codec_, protocol::CodecId::H264);
    EXPECT_EQ(sink->width_, 1920U);
    EXPECT_EQ(sink->height_, 1080U);
    EXPECT_EQ(sink->video_packets_, 2);
    EXPECT_EQ(sink->video_config_packets_, 1);
    EXPECT_EQ(sink->video_keyframes_, 1);
    EXPECT_EQ(sink->video_bytes_, cfg_bytes.size() + key_bytes.size());
}

TEST(NativeSidebarTest, ListenerControlsFollowConnectionState) {
    // Listener off: only Connect and Check connection apply.
    for (const std::string_view off : {std::string_view{"disconnected"}, std::string_view{"error"},
                                       std::string_view{""}}) {
        const auto states = native::listener_control_states(off, true);
        EXPECT_TRUE(states[0]) << off;
        EXPECT_FALSE(states[1]) << off;
        EXPECT_TRUE(states[2]) << off;
        EXPECT_FALSE(states[3]) << off;
    }
    // Listener on: Connect is unavailable; Reconnect, Check and Disconnect apply.
    for (const std::string_view on : {std::string_view{"idle"}, std::string_view{"connecting"},
                                      std::string_view{"streaming"}, std::string_view{"reconnecting"}}) {
        const auto states = native::listener_control_states(on, true);
        EXPECT_FALSE(states[0]) << on;
        EXPECT_TRUE(states[1]) << on;
        EXPECT_TRUE(states[2]) << on;
        EXPECT_TRUE(states[3]) << on;
    }
    // Without a listener callback no control is actionable.
    for (const auto enabled : native::listener_control_states("idle", false)) {
        EXPECT_FALSE(enabled);
    }
    EXPECT_FALSE(native::listener_action_enabled("idle", 0, true));
    EXPECT_TRUE(native::listener_action_enabled("idle", 3, true));
    EXPECT_FALSE(native::listener_action_enabled("idle", 4, true));
}

TEST(NativeSidebarTest, StatusAndStreamLabelsAvoidPlaceholderInternals) {
    EXPECT_EQ(native::status_label("idle", "Listening for a phone."), "LISTENING");
    EXPECT_EQ(native::status_label("connecting", "Pair request from Pixel | Code 123456"), "PAIRING");
    EXPECT_EQ(native::status_label("connecting", "Paired phone connected"), "CONNECTING");
    EXPECT_EQ(native::status_label("streaming", "Live 1920x1080"), "LIVE");
    EXPECT_EQ(native::status_label("disconnected", "Disconnected."), "DISCONNECTED");
    EXPECT_EQ(native::status_label("error", "Cannot open listener."), "ERROR");
    EXPECT_EQ(native::status_label("", ""), "WAITING");

    EXPECT_EQ(native::format_decoder_label("pending"), "--");
    EXPECT_EQ(native::format_decoder_label("vaapi"), "VA-API");
    EXPECT_EQ(native::format_decoder_label("software"), "FFmpeg SW");
    EXPECT_EQ(native::format_renderer_label("opengl"), "OpenGL");
    EXPECT_EQ(native::format_renderer_label(""), "--");
    EXPECT_EQ(native::format_codec_label(""), "--");
    EXPECT_EQ(native::format_codec_label("h264"), "H.264");
    EXPECT_EQ(native::format_codec_label("h265"), "H.265");
}

#ifdef XIASCREEN_HAS_NATIVE_VIEWER
TEST(NativeDecoderTest, DecodesSyntheticH264AndOpusPacketsInMemory) {
    // 1. Encode a real 6-frame 640x360 H.264 GOP (1 IDR + 5 P-frames) in memory if an H.264
    //    encoder is installed, then decode every frame through NativeVideoDecoder (exercising
    //    both HW->SW fallback and FFmpeg-managed HW transfer when VA-API/D3D11VA is active).
    const AVCodec* h264_enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (h264_enc) {
        native::AvCodecContextPtr enc(avcodec_alloc_context3(h264_enc));
        ASSERT_NE(enc, nullptr);
        enc->width = 640;
        enc->height = 360;
        enc->time_base = AVRational{1, 60};
        enc->framerate = AVRational{60, 1};
        enc->pix_fmt = AV_PIX_FMT_YUV420P;
        enc->gop_size = 12;
        enc->max_b_frames = 0;
        ASSERT_EQ(avcodec_open2(enc.get(), h264_enc, nullptr), 0);

        native::AvFramePtr src(av_frame_alloc());
        src->format = AV_PIX_FMT_YUV420P;
        src->width = 640;
        src->height = 360;
        ASSERT_EQ(av_frame_get_buffer(src.get(), 0), 0);

        native::NativeVideoDecoder video_dec(native::HwDecPreference::Auto);
        std::string err;
        ASSERT_TRUE(video_dec.open(protocol::CodecId::H264, 640U, 360U, err)) << err;

        std::vector<native::DecodedVideoFrame> decoded_all;
        native::AvPacketPtr enc_pkt(av_packet_alloc());
        auto drain_packets = [&]() {
            while (avcodec_receive_packet(enc.get(), enc_pkt.get()) == 0) {
                ASSERT_GT(enc_pkt->size, 0);
                const std::span<const std::byte> encoded_span(
                    reinterpret_cast<const std::byte*>(enc_pkt->data),
                    static_cast<std::size_t>(enc_pkt->size));
                const bool is_key = (enc_pkt->flags & AV_PKT_FLAG_KEY) != 0;
                const std::int64_t pts_us = enc_pkt->pts * 16667LL;
                ASSERT_TRUE(video_dec.decode_into(encoded_span, pts_us, is_key, decoded_all, err)) << err;
                av_packet_unref(enc_pkt.get());
            }
        };

        for (int f = 0; f < 6; ++f) {
            ASSERT_EQ(av_frame_make_writable(src.get()), 0);
            std::memset(src->data[0], 60 + f * 25, static_cast<std::size_t>(src->linesize[0]) * 360U);
            std::memset(src->data[1], 128, static_cast<std::size_t>(src->linesize[1]) * 180U);
            std::memset(src->data[2], 128, static_cast<std::size_t>(src->linesize[2]) * 180U);
            src->pts = f;
            ASSERT_EQ(avcodec_send_frame(enc.get(), src.get()), 0);
            drain_packets();
        }
        ASSERT_EQ(avcodec_send_frame(enc.get(), nullptr), 0);
        drain_packets();

        ASSERT_EQ(decoded_all.size(), 6U);
        for (std::size_t i = 0; i < decoded_all.size(); ++i) {
            EXPECT_EQ(decoded_all[i].width, 640);
            EXPECT_EQ(decoded_all[i].height, 360);
            EXPECT_TRUE(decoded_all[i].format == AV_PIX_FMT_YUV420P || decoded_all[i].format == AV_PIX_FMT_NV12);
        }
    }

    // 2. Encode a real 48 kHz stereo 440 Hz sine wave Opus packet and verify NativeAudioDecoder
    //    produces non-silent 48 kHz interleaved float PCM.
    const AVCodec* opus_enc = avcodec_find_encoder(AV_CODEC_ID_OPUS);
    if (opus_enc) {
        native::AvCodecContextPtr enc(avcodec_alloc_context3(opus_enc));
        ASSERT_NE(enc, nullptr);
        enc->sample_rate = 48000;
        av_channel_layout_default(&enc->ch_layout, 2);
        enc->sample_fmt = AV_SAMPLE_FMT_FLT;
        enc->bit_rate = 128000;
        enc->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
        ASSERT_EQ(avcodec_open2(enc.get(), opus_enc, nullptr), 0);

        const int nb_samples = enc->frame_size > 0 ? enc->frame_size : 960;
        native::AvFramePtr audio_src(av_frame_alloc());
        audio_src->nb_samples = nb_samples;
        audio_src->format = enc->sample_fmt;
        audio_src->sample_rate = 48000;
        ASSERT_EQ(av_channel_layout_copy(&audio_src->ch_layout, &enc->ch_layout), 0);
        ASSERT_EQ(av_frame_get_buffer(audio_src.get(), 0), 0);

        auto* samples = reinterpret_cast<float*>(audio_src->data[0]);
        for (int i = 0; i < nb_samples; ++i) {
            const float v = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
            samples[i * 2] = v;
            samples[i * 2 + 1] = v;
        }

        native::NativeAudioDecoder audio_dec;
        std::string err;
        std::span<const std::byte> extradata;
        if (enc->extradata && enc->extradata_size > 0) {
            extradata = std::span<const std::byte>(
                reinterpret_cast<const std::byte*>(enc->extradata),
                static_cast<std::size_t>(enc->extradata_size));
        }
        ASSERT_TRUE(audio_dec.open(protocol::CodecId::Opus, extradata, err)) << err;

        bool saw_signal = false;
        std::size_t total_floats = 0;
        native::AvPacketPtr pkt(av_packet_alloc());
        for (int f = 0; f < 3; ++f) {
            audio_src->pts = static_cast<std::int64_t>(f) * nb_samples;
            ASSERT_EQ(avcodec_send_frame(enc.get(), audio_src.get()), 0);
            while (avcodec_receive_packet(enc.get(), pkt.get()) == 0) {
                std::vector<float> pcm;
                bool has_signal = false;
                const std::span<const std::byte> payload(
                    reinterpret_cast<const std::byte*>(pkt->data),
                    static_cast<std::size_t>(pkt->size));
                ASSERT_TRUE(audio_dec.decode(payload, pkt->pts, pcm, has_signal, err)) << err;
                total_floats += pcm.size();
                if (has_signal) {
                    saw_signal = true;
                }
                av_packet_unref(pkt.get());
            }
        }
        EXPECT_GT(total_floats, 0U);
        EXPECT_TRUE(saw_signal);
    }
}
#endif
