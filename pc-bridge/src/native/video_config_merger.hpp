#pragma once

#include <cstddef>
#include <cstring>
#include <span>
#include <vector>

namespace works::dreamteam::xiascreen::native {

// Merges scrcpy's separate PACKET_FLAG_CONFIG (SPS/PPS/VPS) packets onto subsequent IDR keyframes
// and enforces GOP-safe gating so orphaned delta frames are never fed into the decoder.
class VideoConfigMerger {
public:
    void reset() noexcept {
        config_.clear();
        awaiting_keyframe_ = true;
    }

    void require_keyframe() noexcept {
        awaiting_keyframe_ = true;
    }

    [[nodiscard]] bool awaiting_keyframe() const noexcept {
        return awaiting_keyframe_;
    }

    [[nodiscard]] bool has_config() const noexcept {
        return !config_.empty();
    }

    [[nodiscard]] std::span<const std::byte> config() const noexcept {
        return config_;
    }

    // Populates `out` with a complete decodable access unit and returns true if ready to decode.
    // Returns false for config-only packets or delta packets dropped while awaiting a keyframe.
    [[nodiscard]] bool prepare(
        bool is_config,
        bool is_keyframe,
        std::span<const std::byte> payload,
        std::vector<std::byte>& out) {
        if (is_config) {
            config_.assign(payload.begin(), payload.end());
            return false;
        }

        if (!is_keyframe && awaiting_keyframe_) {
            return false;
        }

        if (is_keyframe) {
            awaiting_keyframe_ = false;
            out.resize(config_.size() + payload.size());
            if (!config_.empty()) {
                std::memcpy(out.data(), config_.data(), config_.size());
            }
            if (!payload.empty()) {
                std::memcpy(out.data() + config_.size(), payload.data(), payload.size());
            }
            return !out.empty();
        }

        out.resize(payload.size());
        if (!payload.empty()) {
            std::memcpy(out.data(), payload.data(), payload.size());
        }
        return !out.empty();
    }

private:
    std::vector<std::byte> config_;
    bool awaiting_keyframe_ = true;
};

} // namespace works::dreamteam::xiascreen::native
