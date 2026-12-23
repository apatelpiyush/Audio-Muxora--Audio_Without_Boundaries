#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace multiaudio::dsp {

constexpr float kPi = 3.14159265358979323846f;

/// Lock-free single-producer single-consumer ring buffer for raw interleaved audio samples.
/// Safe to use between a capture thread and a real-time DSP/playback thread without mutexes.
template <typename T>
class SpscRingBuffer {
public:
    explicit SpscRingBuffer(size_t capacity_samples)
        : capacity_(next_power_of_two(std::max<size_t>(64, capacity_samples))),
          mask_(capacity_ - 1),
          buffer_(capacity_, T{}) {}

    size_t capacity() const { return capacity_; }

    size_t available_read() const {
        const size_t w = write_idx_.load(std::memory_order_acquire);
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        return w - r;
    }

    size_t available_write() const {
        const size_t w = write_idx_.load(std::memory_order_relaxed);
        const size_t r = read_idx_.load(std::memory_order_acquire);
        return capacity_ - (w - r);
    }

    size_t push(const T* data, size_t count) {
        const size_t w = write_idx_.load(std::memory_order_relaxed);
        const size_t r = read_idx_.load(std::memory_order_acquire);
        const size_t free_space = capacity_ - (w - r);
        const size_t to_write = std::min(count, free_space);
        for (size_t i = 0; i < to_write; ++i) {
            buffer_[(w + i) & mask_] = data[i];
        }
        write_idx_.store(w + to_write, std::memory_order_release);
        return to_write;
    }

    size_t pop(T* out, size_t count) {
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        const size_t w = write_idx_.load(std::memory_order_acquire);
        const size_t avail = w - r;
        const size_t to_read = std::min(count, avail);
        for (size_t i = 0; i < to_read; ++i) {
            out[i] = buffer_[(r + i) & mask_];
        }
        read_idx_.store(r + to_read, std::memory_order_release);
        return to_read;
    }

    void reset() {
        read_idx_.store(0, std::memory_order_release);
        write_idx_.store(0, std::memory_order_release);
    }

private:
    static size_t next_power_of_two(size_t n) {
        size_t p = 1;
        while (p < n) p <<= 1;
        return p;
    }

    const size_t capacity_;
    const size_t mask_;
    std::vector<T> buffer_;
    alignas(64) std::atomic<size_t> write_idx_{0};
    alignas(64) std::atomic<size_t> read_idx_{0};
};

/// Smooth soft-clip limiter so boosting volume above 100% never harshly clips speakers or ears.
inline float soft_limit(float x) {
    constexpr float kThreshold = 0.92f;
    const float abs_x = std::fabs(x);
    if (abs_x <= kThreshold) return x;
    const float sign = x >= 0.0f ? 1.0f : -1.0f;
    const float excess = abs_x - kThreshold;
    const float headroom = 1.0f - kThreshold;
    return sign * (kThreshold + headroom * std::tanh(excess / headroom));
}

/// Real-time stereo float32 delay line + click-free delay crossfade + smoothed gain/mute.
/// Supports instant live delay slider adjustments without killing/restarting audio streams.
class ChannelProcessor {
public:
    ChannelProcessor(uint32_t sample_rate = 48000, uint32_t max_delay_ms = 1000)
        : sample_rate_(sample_rate),
          max_delay_frames_(static_cast<size_t>(sample_rate) * max_delay_ms / 1000 + 256),
          ring_(max_delay_frames_ * 2, 0.0f),
          crossfade_len_(std::max<uint32_t>(64, sample_rate / 100)), // 10 ms click-free crossfade
          gain_coeff_(1.0f - std::exp(-1.0f / (sample_rate * 0.008f))) {} // ~8 ms smooth ramp

    void set_delay_ms(int delay_ms) {
        const double clamped_ms = std::clamp<double>(delay_ms, 0.0, 1000.0);
        const size_t target = std::min(
            max_delay_frames_ - 1,
            static_cast<size_t>(std::llround(clamped_ms * sample_rate_ / 1000.0))
        );
        target_delay_frames_.store(target, std::memory_order_release);
    }

    size_t current_delay_frames() const { return active_delay_frames_; }
    size_t target_delay_frames() const { return target_delay_frames_.load(std::memory_order_acquire); }

    void set_volume(float volume) {
        target_volume_.store(std::clamp(volume, 0.0f, 1.5f), std::memory_order_release);
    }

    void set_mute(bool muted) {
        muted_.store(muted, std::memory_order_release);
    }

    void reset() {
        std::fill(ring_.begin(), ring_.end(), 0.0f);
        write_frame_ = 0;
        active_delay_frames_ = target_delay_frames_.load(std::memory_order_acquire);
        old_delay_frames_ = active_delay_frames_;
        crossfade_pos_ = crossfade_len_;
        current_gain_ = muted_.load(std::memory_order_acquire) ? 0.0f : target_volume_.load(std::memory_order_acquire);
    }

    /// Process an interleaved stereo float32 block (frames * 2 samples).
    void process_stereo(const float* in_interleaved, float* out_interleaved, size_t frames) {
        const size_t desired_delay = target_delay_frames_.load(std::memory_order_acquire);
        const float target_gain = muted_.load(std::memory_order_acquire)
            ? 0.0f
            : target_volume_.load(std::memory_order_acquire);

        if (desired_delay != active_delay_frames_ && crossfade_pos_ >= crossfade_len_) {
            old_delay_frames_ = active_delay_frames_;
            active_delay_frames_ = desired_delay;
            crossfade_pos_ = 0;
        }

        for (size_t f = 0; f < frames; ++f) {
            const float in_l = in_interleaved[f * 2];
            const float in_r = in_interleaved[f * 2 + 1];

            // Write current input sample into circular stereo buffer.
            const size_t w_idx = write_frame_ * 2;
            ring_[w_idx] = in_l;
            ring_[w_idx + 1] = in_r;

            float dry_l = 0.0f;
            float dry_r = 0.0f;
            read_delayed(active_delay_frames_, dry_l, dry_r);

            if (crossfade_pos_ < crossfade_len_) {
                float old_l = 0.0f;
                float old_r = 0.0f;
                read_delayed(old_delay_frames_, old_l, old_r);
                const float alpha = static_cast<float>(crossfade_pos_) / static_cast<float>(crossfade_len_);
                dry_l = old_l * (1.0f - alpha) + dry_l * alpha;
                dry_r = old_r * (1.0f - alpha) + dry_r * alpha;
                ++crossfade_pos_;
            }

            // Smooth gain ramp eliminates zipper noise on volume/mute changes.
            current_gain_ += (target_gain - current_gain_) * gain_coeff_;
            if (std::fabs(current_gain_ - target_gain) < 1e-5f) {
                current_gain_ = target_gain;
            }

            out_interleaved[f * 2] = soft_limit(dry_l * current_gain_);
            out_interleaved[f * 2 + 1] = soft_limit(dry_r * current_gain_);

            write_frame_ = (write_frame_ + 1) % max_delay_frames_;
        }
    }

private:
    void read_delayed(size_t delay_frames, float& out_l, float& out_r) const {
        const size_t read_frame = (write_frame_ + max_delay_frames_ - delay_frames) % max_delay_frames_;
        const size_t r_idx = read_frame * 2;
        out_l = ring_[r_idx];
        out_r = ring_[r_idx + 1];
    }

    uint32_t sample_rate_;
    size_t max_delay_frames_;
    std::vector<float> ring_;
    size_t write_frame_ = 0;

    std::atomic<size_t> target_delay_frames_{0};
    size_t active_delay_frames_ = 0;
    size_t old_delay_frames_ = 0;
    uint32_t crossfade_len_;
    uint32_t crossfade_pos_ = 0;

    std::atomic<float> target_volume_{1.0f};
    std::atomic<bool> muted_{false};
    float current_gain_ = 1.0f;
    float gain_coeff_;
};

/// Real-time 3-pulse percussive sync click generator injected directly into the DSP bus.
class SyncPingGenerator {
public:
    explicit SyncPingGenerator(uint32_t sample_rate = 48000)
        : sample_rate_(sample_rate),
          pulse_len_(sample_rate * 35 / 1000),
          interval_len_(sample_rate * 520 / 1000) {}

    void trigger() {
        pending_trigger_.store(true, std::memory_order_release);
    }

    bool is_playing() const {
        return active_ || pending_trigger_.load(std::memory_order_acquire);
    }

    void mix_into_stereo(float* interleaved, size_t frames) {
        if (pending_trigger_.exchange(false, std::memory_order_acq_rel)) {
            active_ = true;
            cursor_ = 0;
        }
        if (!active_) return;

        const size_t total_len = interval_len_ * kPulseCount;
        for (size_t f = 0; f < frames; ++f) {
            if (cursor_ >= total_len) {
                active_ = false;
                break;
            }
            const size_t pulse_idx = cursor_ / interval_len_;
            const size_t local = cursor_ % interval_len_;
            if (local < pulse_len_) {
                const float t = static_cast<float>(local) / static_cast<float>(sample_rate_);
                const float freq = (pulse_idx == 0) ? 1480.0f : 1046.5f;
                const float attack = std::min(1.0f, static_cast<float>(local) / std::max(1.0f, sample_rate_ * 0.0005f));
                const float env = attack * std::exp(-t * 140.0f);
                const float s = (0.72f * std::sin(2.0f * kPi * freq * t) + 0.28f * std::sin(4.0f * kPi * freq * t)) * env * 0.65f;
                interleaved[f * 2] = soft_limit(interleaved[f * 2] + s);
                interleaved[f * 2 + 1] = soft_limit(interleaved[f * 2 + 1] + s);
            }
            ++cursor_;
        }
    }

private:
    static constexpr size_t kPulseCount = 3;
    uint32_t sample_rate_;
    size_t pulse_len_;
    size_t interval_len_;
    std::atomic<bool> pending_trigger_{false};
    bool active_ = false;
    size_t cursor_ = 0;
};

/// Stereo RMS + Peak meter for real-time visualization in the HTML/CSS UI.
struct StereoLevel {
    float rms_l = 0.0f;
    float rms_r = 0.0f;
    float peak_l = 0.0f;
    float peak_r = 0.0f;
};

inline StereoLevel compute_stereo_level(const float* interleaved, size_t frames) {
    if (frames == 0) return {};
    double sum_sq_l = 0.0;
    double sum_sq_r = 0.0;
    float peak_l = 0.0f;
    float peak_r = 0.0f;
    for (size_t f = 0; f < frames; ++f) {
        const float l = interleaved[f * 2];
        const float r = interleaved[f * 2 + 1];
        sum_sq_l += static_cast<double>(l) * static_cast<double>(l);
        sum_sq_r += static_cast<double>(r) * static_cast<double>(r);
        peak_l = std::max(peak_l, std::fabs(l));
        peak_r = std::max(peak_r, std::fabs(r));
    }
    return {
        static_cast<float>(std::sqrt(sum_sq_l / frames)),
        static_cast<float>(std::sqrt(sum_sq_r / frames)),
        peak_l,
        peak_r,
    };
}

} // namespace multiaudio::dsp
