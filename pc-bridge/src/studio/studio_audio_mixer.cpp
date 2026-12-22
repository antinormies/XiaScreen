#include "studio/studio_audio_mixer.hpp"

#include <algorithm>
#include <cmath>

namespace works::dreamteam::xiascreen::studio {

void StudioAudioMixer::set_config(const MixerConfig& cfg) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = cfg;
    config_.phone.gain = std::clamp(config_.phone.gain, 0.0f, 2.0f);
    config_.mic.gain = std::clamp(config_.mic.gain, 0.0f, 2.0f);
    config_.tts.gain = std::clamp(config_.tts.gain, 0.0f, 2.0f);
    config_.master_gain = std::clamp(config_.master_gain, 0.0f, 2.0f);
}

MixerConfig StudioAudioMixer::config() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

void StudioAudioMixer::push_pcm(
    Source source,
    std::span<const float> samples,
    int channels,
    int sample_rate) {
    if (samples.empty() || (channels != 1 && channels != 2) || sample_rate <= 0) {
        return;
    }

    const std::size_t in_frames = samples.size() / static_cast<std::size_t>(channels);
    if (in_frames == 0U) {
        return;
    }

    std::vector<float> stereo_48k;
    if (sample_rate == kSampleRate) {
        stereo_48k.resize(in_frames * 2U);
        if (channels == 2) {
            std::copy(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(in_frames * 2U), stereo_48k.begin());
        } else {
            for (std::size_t i = 0; i < in_frames; ++i) {
                stereo_48k[i * 2U] = samples[i];
                stereo_48k[i * 2U + 1U] = samples[i];
            }
        }
    } else {
        // Lightweight linear resampler to 48 kHz stereo (for 24 kHz Edge TTS or 44.1 kHz mics).
        const double ratio = static_cast<double>(kSampleRate) / static_cast<double>(sample_rate);
        const std::size_t out_frames = std::max<std::size_t>(1U, static_cast<std::size_t>(std::llround(in_frames * ratio)));
        stereo_48k.resize(out_frames * 2U);
        for (std::size_t i = 0; i < out_frames; ++i) {
            const double src_pos = static_cast<double>(i) / ratio;
            const std::size_t idx0 = std::min<std::size_t>(static_cast<std::size_t>(src_pos), in_frames - 1U);
            const std::size_t idx1 = std::min<std::size_t>(idx0 + 1U, in_frames - 1U);
            const float frac = static_cast<float>(src_pos - static_cast<double>(idx0));
            auto sample_at = [&](std::size_t frame_idx, int ch) -> float {
                return (channels == 2) ? samples[frame_idx * 2U + static_cast<std::size_t>(ch)] : samples[frame_idx];
            };
            stereo_48k[i * 2U] = sample_at(idx0, 0) * (1.0f - frac) + sample_at(idx1, 0) * frac;
            stereo_48k[i * 2U + 1U] = sample_at(idx0, 1) * (1.0f - frac) + sample_at(idx1, 1) * frac;
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto& q = (source == Source::Phone) ? phone_q_ : (source == Source::Mic ? mic_q_ : tts_q_);
    q.insert(q.end(), stereo_48k.begin(), stereo_48k.end());
    // Trim oldest samples if bounded 250 ms cap is exceeded.
    while (q.size() > kMaxBufferedFloatsPerSource) {
        const std::size_t excess = q.size() - kMaxBufferedFloatsPerSource;
        const std::size_t aligned = (excess + 1U) & ~std::size_t{1U};
        q.erase(q.begin(), q.begin() + static_cast<std::ptrdiff_t>(std::min(aligned, q.size())));
    }
}

void StudioAudioMixer::clear_source(Source source) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& q = (source == Source::Phone) ? phone_q_ : (source == Source::Mic ? mic_q_ : tts_q_);
    q.clear();
}

void StudioAudioMixer::clear_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    phone_q_.clear();
    mic_q_.clear();
    tts_q_.clear();
}

void StudioAudioMixer::reset_clock() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    total_mixed_frames_ = 0;
}

MixerLevels StudioAudioMixer::levels() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return levels_;
}

float StudioAudioMixer::soft_clip(float sample) noexcept {
    if (sample > 1.0f) {
        return std::tanh(sample);
    }
    if (sample < -1.0f) {
        return std::tanh(sample);
    }
    return sample;
}

void StudioAudioMixer::pop_source_locked(
    std::deque<float>& q,
    std::vector<float>& dst,
    std::size_t floats_needed) {
    dst.assign(floats_needed, 0.0f);
    const std::size_t take = std::min(floats_needed, q.size());
    for (std::size_t i = 0; i < take; ++i) {
        dst[i] = q.front();
        q.pop_front();
    }
}

std::int64_t StudioAudioMixer::mix_frame(
    std::vector<float>& program_out,
    std::vector<float>& monitor_out,
    std::size_t num_frames) {
    const std::size_t floats_needed = num_frames * kChannels;
    program_out.assign(floats_needed, 0.0f);
    monitor_out.assign(floats_needed, 0.0f);

    std::vector<float> phone_buf;
    std::vector<float> mic_buf;
    std::vector<float> tts_buf;
    MixerConfig cfg;
    std::int64_t pts_us = 0;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        cfg = config_;
        pop_source_locked(phone_q_, phone_buf, floats_needed);
        pop_source_locked(mic_q_, mic_buf, floats_needed);
        pop_source_locked(tts_q_, tts_buf, floats_needed);
        pts_us = static_cast<std::int64_t>((total_mixed_frames_ * 1000000ULL) / kSampleRate);
        total_mixed_frames_ += num_frames;
    }

    const float p_gain = cfg.phone.muted ? 0.0f : cfg.phone.gain;
    const float m_gain = cfg.mic.muted ? 0.0f : cfg.mic.gain;
    const float t_gain = cfg.tts.muted ? 0.0f : cfg.tts.gain;
    const float master_gain = cfg.master_muted ? 0.0f : cfg.master_gain;

    double p_sq = 0.0;
    double m_sq = 0.0;
    double t_sq = 0.0;
    double master_sq = 0.0;

    for (std::size_t i = 0; i < floats_needed; ++i) {
        const float pv = phone_buf[i] * p_gain;
        const float mv = mic_buf[i] * m_gain;
        const float tv = tts_buf[i] * t_gain;

        const float prog = soft_clip((pv + mv + tv) * master_gain);
        const float mon = soft_clip(
            ((cfg.phone.monitor ? pv : 0.0f) +
             (cfg.mic.monitor ? mv : 0.0f) +
             (cfg.tts.monitor ? tv : 0.0f)) *
            master_gain);

        program_out[i] = prog;
        monitor_out[i] = mon;

        p_sq += static_cast<double>(pv) * pv;
        m_sq += static_cast<double>(mv) * mv;
        t_sq += static_cast<double>(tv) * tv;
        master_sq += static_cast<double>(prog) * prog;
    }

    auto rms = [floats_needed](double sum_sq) -> float {
        if (floats_needed == 0U) return 0.0f;
        return std::min(1.0f, static_cast<float>(std::sqrt(sum_sq / static_cast<double>(floats_needed))));
    };

    std::lock_guard<std::mutex> lock(mutex_);
    levels_.phone = rms(p_sq);
    levels_.mic = rms(m_sq);
    levels_.tts = rms(t_sq);
    levels_.master = rms(master_sq);
    return pts_us;
}

} // namespace works::dreamteam::xiascreen::studio
