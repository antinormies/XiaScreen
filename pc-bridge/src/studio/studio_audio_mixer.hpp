#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <span>
#include <vector>

namespace works::dreamteam::xiascreen::studio {

struct AudioBusSettings {
    float gain = 1.0f;
    bool muted = false;
    bool monitor = true;
};

struct MixerConfig {
    AudioBusSettings phone{.gain = 1.0f, .muted = false, .monitor = true};
    AudioBusSettings mic{.gain = 1.0f, .muted = true, .monitor = false};
    AudioBusSettings tts{.gain = 1.0f, .muted = false, .monitor = true};
    float master_gain = 1.0f;
    bool master_muted = false;
};

struct MixerLevels {
    float phone = 0.0f;
    float mic = 0.0f;
    float tts = 0.0f;
    float master = 0.0f;
};

// Independent 48 kHz stereo float32 audio mixer with bounded per-source queues.
// Produces deterministic 1024-sample stereo frames on its own sample clock for
// both the broadcast program AAC encoder and optional local monitor output.
class StudioAudioMixer {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;
    static constexpr std::size_t kFrameSamples = 1024U; // 21.333 ms per AAC frame
    // Bounded at ~250 ms per source (12,000 stereo frames = 24,000 floats) so latency never grows unbounded.
    static constexpr std::size_t kMaxBufferedFloatsPerSource = 12000U * kChannels;

    enum class Source : std::uint8_t {
        Phone = 0,
        Mic = 1,
        Tts = 2,
    };

    void set_config(const MixerConfig& cfg);
    [[nodiscard]] MixerConfig config() const;

    // Pushes interleaved float32 PCM (1 or 2 channels, arbitrary sample rate -> resampled to 48 kHz stereo).
    void push_pcm(
        Source source,
        std::span<const float> samples,
        int channels,
        int sample_rate);

    void clear_source(Source source);
    void clear_all();

    // Mixes exactly `num_frames` stereo frames (default 1024) into `program_out` (length = num_frames * 2)
    // and `monitor_out` (length = num_frames * 2). Returns sample-clock PTS in microseconds.
    std::int64_t mix_frame(
        std::vector<float>& program_out,
        std::vector<float>& monitor_out,
        std::size_t num_frames = kFrameSamples);

    void reset_clock() noexcept;
    [[nodiscard]] MixerLevels levels() const noexcept;

private:
    static float soft_clip(float sample) noexcept;
    void pop_source_locked(std::deque<float>& q, std::vector<float>& dst, std::size_t floats_needed);

    mutable std::mutex mutex_;
    MixerConfig config_{};
    std::deque<float> phone_q_;
    std::deque<float> mic_q_;
    std::deque<float> tts_q_;
    std::uint64_t total_mixed_frames_ = 0;
    MixerLevels levels_{};
};

} // namespace works::dreamteam::xiascreen::studio
