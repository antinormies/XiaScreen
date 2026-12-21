#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>

namespace works::dreamteam::xiascreen::native {

// Single-slot thread-safe latest-frame mailbox between the video decode thread and the
// main render thread. Replacing an unconsumed decoded frame sheds display latency without
// ever dropping pre-decode reference (P) frames from the codec stream.
template <typename FrameT>
class LatestFrameMailbox {
public:
    // Stores the newest decoded frame. Returns true if an unconsumed frame was overwritten.
    [[nodiscard]] bool push(FrameT frame) {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool overwritten = slot_.has_value();
        if (overwritten) {
            ++skipped_count_;
        }
        slot_.emplace(std::move(frame));
        return overwritten;
    }

    // Moves the latest frame out if present. Returns false if no new frame is ready.
    [[nodiscard]] bool try_take(FrameT& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!slot_.has_value()) {
            return false;
        }
        out = std::move(*slot_);
        slot_.reset();
        return true;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        slot_.reset();
    }

    [[nodiscard]] bool has_frame() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return slot_.has_value();
    }

    [[nodiscard]] std::uint64_t skipped_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return skipped_count_;
    }

private:
    mutable std::mutex mutex_;
    std::optional<FrameT> slot_;
    std::uint64_t skipped_count_ = 0;
};

} // namespace works::dreamteam::xiascreen::native
