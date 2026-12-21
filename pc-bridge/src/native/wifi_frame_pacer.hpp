#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

namespace works::dreamteam::xiascreen::native {

struct WifiPacerConfig {
    // Target PTS-based playout smoothing delay on Wi-Fi (0 disables smoothing).
    // Strictly bounded to keep interactive latency low.
    std::uint32_t target_delay_ms = 60U;

    // Maximum decoded frames buffered locally before dropping oldest frames.
    // 0 selects an automatic cap from target_delay_ms with burst headroom.
    std::size_t max_buffered_frames = 0U;

    // Sliding-window bucket duration for tracking minimum (arrival - pts) clock offset.
    std::chrono::milliseconds clock_window{2500};

    // Maximum extra local dwell allowed above target_delay_ms regardless of clock shifts.
    std::chrono::milliseconds max_local_dwell_headroom{30};

    // PTS backward jump or forward idle gap (us) that re-anchors the clock immediately.
    std::int64_t pts_discontinuity_us = 500000;
};

// Thread-safe decoded-frame presentation queue between the video decode thread and
// the SDL3 main render thread.
//
// - Over USB (or when target_delay_ms == 0): behaves identically to the single-slot
//   LatestFrameMailbox (zero added latency, immediate presentation, newest wins).
// - Over Wi-Fi (when wifi_smoothing is enabled and target_delay_ms > 0): holds a
//   strictly bounded FIFO of decoded frames and schedules presentation from encoder
//   PTS against a sliding-window minimum clock offset. This absorbs Wi-Fi TCP burst
//   arrivals without losing frames in a 1-slot mailbox, paces catch-up frames smoothly,
//   never fakes frames, and drops oldest post-decode frames cleanly if local backlog
//   exceeds the latency cap (preserving the H.264/H.265 GOP chain).
template <typename FrameT, typename ClockT = std::chrono::steady_clock>
class WifiFramePacer {
public:
    using Clock = ClockT;
    using TimePoint = typename Clock::time_point;

    explicit WifiFramePacer(WifiPacerConfig config = {})
        : config_(config),
          effective_max_frames_(resolve_max_frames(config_)) {}

    void set_config(WifiPacerConfig config) {
        std::lock_guard<std::mutex> lock(mutex_);
        config_ = config;
        effective_max_frames_ = resolve_max_frames(config_);
        enforce_bounds_locked();
    }

    [[nodiscard]] WifiPacerConfig config() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return config_;
    }

    // Enables or disables Wi-Fi PTS smoothing (called when session transport changes).
    // Returns the number of queued frames discarded if shrinking back to single-slot USB mode.
    std::size_t set_wifi_smoothing(bool enabled) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (wifi_smoothing_enabled_ == enabled) {
            return 0U;
        }
        wifi_smoothing_enabled_ = enabled;
        clock_anchored_ = false;
        has_presented_ = false;
        last_input_pts_us_ = 0;

        if (!is_smoothing_active_locked() && queue_.size() > 1U) {
            const std::size_t dropped = queue_.size() - 1U;
            auto newest = std::move(queue_.back());
            newest.present_immediately = true;
            queue_.clear();
            queue_.push_back(std::move(newest));
            skipped_count_ += dropped;
            return dropped;
        }
        return 0U;
    }

    [[nodiscard]] bool is_smoothing_active() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return is_smoothing_active_locked();
    }

    // Pushes a newly decoded frame. Returns the number of older unpresented frames
    // dropped/overwritten so callers can report honest skipped-frame metrics.
    [[nodiscard]] std::size_t push(
        FrameT frame,
        std::int64_t pts_us,
        TimePoint now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!is_smoothing_active_locked()) {
            const std::size_t dropped = queue_.size();
            queue_.clear();
            queue_.push_back(Entry{
                .frame = std::move(frame),
                .pts_us = pts_us,
                .arrival_time = now,
                .present_immediately = true,
            });
            skipped_count_ += dropped;
            return dropped;
        }

        const auto now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                now.time_since_epoch())
                                .count();
        const std::int64_t offset_us = now_us - pts_us;

        const bool discontinuity =
            !clock_anchored_ ||
            pts_us < last_input_pts_us_ ||
            (pts_us - last_input_pts_us_) > config_.pts_discontinuity_us;

        bool present_immediately = false;
        if (discontinuity) {
            clock_anchored_ = true;
            window_start_ = now;
            current_window_min_offset_us_ = offset_us;
            prev_window_min_offset_us_ = offset_us;
            // Present first frame after startup or static-screen idle immediately for crisp UI response.
            present_immediately = queue_.empty();
        } else {
            if (now - window_start_ >= config_.clock_window) {
                prev_window_min_offset_us_ = current_window_min_offset_us_;
                current_window_min_offset_us_ = offset_us;
                window_start_ = now;
            } else if (offset_us < current_window_min_offset_us_) {
                current_window_min_offset_us_ = offset_us;
            }
        }
        last_input_pts_us_ = pts_us;

        queue_.push_back(Entry{
            .frame = std::move(frame),
            .pts_us = pts_us,
            .arrival_time = now,
            .present_immediately = present_immediately,
        });

        return enforce_bounds_locked();
    }

    // Returns the scheduled presentation time for the oldest queued frame, if any.
    [[nodiscard]] std::optional<TimePoint> next_present_time() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) {
            return std::nullopt;
        }
        return compute_due_time_locked(queue_.front(), queue_.size());
    }

    // Pops the oldest queued frame if it is due for presentation at `now`.
    [[nodiscard]] bool try_pop_ready(TimePoint now, FrameT& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) {
            return false;
        }
        const TimePoint due = compute_due_time_locked(queue_.front(), queue_.size());
        if (now < due) {
            return false;
        }
        out = std::move(queue_.front().frame);
        queue_.pop_front();
        last_present_time_ = now;
        has_presented_ = true;
        return true;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
        clock_anchored_ = false;
        has_presented_ = false;
        last_input_pts_us_ = 0;
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

    [[nodiscard]] bool empty() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.empty();
    }

    [[nodiscard]] std::uint64_t skipped_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return skipped_count_;
    }

private:
    struct Entry {
        FrameT frame;
        std::int64_t pts_us = 0;
        TimePoint arrival_time{};
        bool present_immediately = false;
    };

    [[nodiscard]] static std::size_t resolve_max_frames(const WifiPacerConfig& cfg) noexcept {
        if (cfg.max_buffered_frames > 0U) {
            return cfg.max_buffered_frames;
        }
        const std::size_t steady_frames = static_cast<std::size_t>(cfg.target_delay_ms / 16U);
        return std::clamp<std::size_t>(steady_frames + 5U, 6U, 14U);
    }

    [[nodiscard]] static std::chrono::microseconds catchup_min_spacing(std::size_t queue_len) noexcept {
        // When late burst frames are queued, pace catch-up smoothly instead of dumping
        // frames 2 ms apart; progressively accelerate as the bounded queue fills so
        // moderate Wi-Fi bursts drain cleanly without dropping frames.
        if (queue_len <= 2U) {
            return std::chrono::microseconds{14500};
        }
        if (queue_len == 3U) {
            return std::chrono::microseconds{13000};
        }
        if (queue_len == 4U) {
            return std::chrono::microseconds{11000};
        }
        if (queue_len == 5U) {
            return std::chrono::microseconds{8500};
        }
        return std::chrono::microseconds{5000};
    }

    [[nodiscard]] bool is_smoothing_active_locked() const noexcept {
        return wifi_smoothing_enabled_ && config_.target_delay_ms > 0U;
    }

    std::size_t enforce_bounds_locked() {
        const std::size_t cap = is_smoothing_active_locked() ? effective_max_frames_ : 1U;
        std::size_t dropped = 0U;
        while (queue_.size() > cap) {
            queue_.pop_front();
            ++dropped;
        }
        skipped_count_ += dropped;
        return dropped;
    }

    [[nodiscard]] TimePoint compute_due_time_locked(const Entry& front, std::size_t queue_len) const noexcept {
        if (!is_smoothing_active_locked() || front.present_immediately) {
            return front.arrival_time;
        }

        const std::int64_t base_offset_us =
            std::min(prev_window_min_offset_us_, current_window_min_offset_us_);
        const std::int64_t target_delay_us =
            static_cast<std::int64_t>(config_.target_delay_ms) * 1000LL;
        const std::int64_t pts_due_us = base_offset_us + front.pts_us + target_delay_us;

        TimePoint due{
            std::chrono::duration_cast<typename Clock::duration>(std::chrono::microseconds{pts_due_us})};

        if (has_presented_) {
            const TimePoint earliest = last_present_time_ + catchup_min_spacing(queue_len);
            if (earliest > due) {
                due = earliest;
            }
        }

        const TimePoint max_hold =
            front.arrival_time +
            std::chrono::milliseconds{config_.target_delay_ms} +
            config_.max_local_dwell_headroom;
        if (due > max_hold) {
            due = max_hold;
        }

        if (due < front.arrival_time) {
            due = front.arrival_time;
        }
        return due;
    }

    mutable std::mutex mutex_;
    WifiPacerConfig config_;
    std::size_t effective_max_frames_ = 8U;
    bool wifi_smoothing_enabled_ = false;

    std::deque<Entry> queue_;
    bool clock_anchored_ = false;
    TimePoint window_start_{};
    std::int64_t current_window_min_offset_us_ = 0;
    std::int64_t prev_window_min_offset_us_ = 0;
    std::int64_t last_input_pts_us_ = 0;

    bool has_presented_ = false;
    TimePoint last_present_time_{};
    std::uint64_t skipped_count_ = 0;
};

} // namespace works::dreamteam::xiascreen::native
