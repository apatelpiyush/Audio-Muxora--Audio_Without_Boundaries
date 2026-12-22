#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace multiaudio::dsp {

/// Normalize an interleaved PCM frame buffer of arbitrary channel count into stereo float32.
/// Supports float32, int16, int24 (packed 3-byte), and int32 sources.
enum class SampleFormat {
    Float32,
    Int16,
    Int24,
    Int32,
};

inline void convert_to_stereo_f32(
    const void* src,
    SampleFormat fmt,
    uint32_t src_channels,
    size_t frames,
    std::vector<float>& out_stereo
) {
    out_stereo.resize(frames * 2);
    if (frames == 0 || src_channels == 0) return;

    const auto* bytes = static_cast<const uint8_t*>(src);
    const size_t bytes_per_sample = (fmt == SampleFormat::Int16) ? 2
                                  : (fmt == SampleFormat::Int24) ? 3
                                  : 4;
    const size_t stride = static_cast<size_t>(src_channels) * bytes_per_sample;

    auto read_sample = [&](const uint8_t* ptr) -> float {
        switch (fmt) {
            case SampleFormat::Float32: {
                float v = 0.0f;
                std::memcpy(&v, ptr, sizeof(float));
                return std::isfinite(v) ? v : 0.0f;
            }
            case SampleFormat::Int16: {
                int16_t v = 0;
                std::memcpy(&v, ptr, sizeof(int16_t));
                return static_cast<float>(v) / 32768.0f;
            }
            case SampleFormat::Int24: {
                int32_t v = (static_cast<int32_t>(ptr[0]) << 8)
                          | (static_cast<int32_t>(ptr[1]) << 16)
                          | (static_cast<int32_t>(ptr[2]) << 24);
                return static_cast<float>(v) / 2147483648.0f;
            }
            case SampleFormat::Int32: {
                int32_t v = 0;
                std::memcpy(&v, ptr, sizeof(int32_t));
                return static_cast<float>(v) / 2147483648.0f;
            }
        }
        return 0.0f;
    };

    for (size_t f = 0; f < frames; ++f) {
        const uint8_t* frame_ptr = bytes + f * stride;
        const float ch0 = read_sample(frame_ptr);
        const float ch1 = (src_channels >= 2) ? read_sample(frame_ptr + bytes_per_sample) : ch0;

        float l = ch0;
        float r = ch1;
        // Downmix center/surround channels softly for 5.1 / 7.1 endpoints.
        if (src_channels >= 3) {
            const float center = read_sample(frame_ptr + 2 * bytes_per_sample) * 0.7071f;
            l += center;
            r += center;
        }
        if (src_channels >= 6) {
            const float sl = read_sample(frame_ptr + 4 * bytes_per_sample) * 0.5f;
            const float sr = read_sample(frame_ptr + 5 * bytes_per_sample) * 0.5f;
            l += sl;
            r += sr;
        }
        if (src_channels >= 8) {
            const float bl = read_sample(frame_ptr + 6 * bytes_per_sample) * 0.5f;
            const float br = read_sample(frame_ptr + 7 * bytes_per_sample) * 0.5f;
            l += bl;
            r += br;
        }
        if (src_channels > 2) {
            l *= 0.7071f;
            r *= 0.7071f;
        }
        out_stereo[f * 2] = l;
        out_stereo[f * 2 + 1] = r;
    }
}

/// Convert stereo float32 interleaved samples into a target endpoint's native sample format/channels.
inline void convert_from_stereo_f32(
    const float* stereo_in,
    size_t frames,
    SampleFormat dst_fmt,
    uint32_t dst_channels,
    void* dst_out
) {
    if (frames == 0 || dst_channels == 0) return;
    auto* bytes = static_cast<uint8_t*>(dst_out);
    const size_t bytes_per_sample = (dst_fmt == SampleFormat::Int16) ? 2
                                  : (dst_fmt == SampleFormat::Int24) ? 3
                                  : 4;
    const size_t stride = static_cast<size_t>(dst_channels) * bytes_per_sample;

    auto write_sample = [&](uint8_t* ptr, float x) {
        const float c = std::clamp(x, -1.0f, 1.0f);
        switch (dst_fmt) {
            case SampleFormat::Float32: {
                std::memcpy(ptr, &c, sizeof(float));
                break;
            }
            case SampleFormat::Int16: {
                const int16_t v = static_cast<int16_t>(std::lrint(c * 32767.0f));
                std::memcpy(ptr, &v, sizeof(int16_t));
                break;
            }
            case SampleFormat::Int24: {
                const int32_t v = static_cast<int32_t>(std::lrint(c * 8388607.0f));
                ptr[0] = static_cast<uint8_t>(v & 0xFF);
                ptr[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
                ptr[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
                break;
            }
            case SampleFormat::Int32: {
                const int32_t v = static_cast<int32_t>(std::llrint(static_cast<double>(c) * 2147483647.0));
                std::memcpy(ptr, &v, sizeof(int32_t));
                break;
            }
        }
    };

    for (size_t f = 0; f < frames; ++f) {
        const float l = stereo_in[f * 2];
        const float r = stereo_in[f * 2 + 1];
        uint8_t* frame_ptr = bytes + f * stride;
        if (dst_channels == 1) {
            write_sample(frame_ptr, 0.5f * (l + r));
        } else {
            write_sample(frame_ptr, l);
            write_sample(frame_ptr + bytes_per_sample, r);
            for (uint32_t ch = 2; ch < dst_channels; ++ch) {
                write_sample(frame_ptr + static_cast<size_t>(ch) * bytes_per_sample, 0.0f);
            }
        }
    }
}

/// Lightweight streaming linear resampler for stereo float32 (handles 44.1 kHz <-> 48 kHz etc.).
class StereoResampler {
public:
    StereoResampler(uint32_t src_rate, uint32_t dst_rate) {
        set_rates(src_rate, dst_rate);
    }

    void set_rates(uint32_t src_rate, uint32_t dst_rate) {
        src_rate_ = std::max<uint32_t>(8000, src_rate);
        dst_rate_ = std::max<uint32_t>(8000, dst_rate);
        step_ = static_cast<double>(src_rate_) / static_cast<double>(dst_rate_);
        phase_ = 0.0;
        prev_l_ = 0.0f;
        prev_r_ = 0.0f;
        has_prev_ = false;
    }

    bool is_passthrough() const { return src_rate_ == dst_rate_; }

    void process(const float* in_stereo, size_t in_frames, std::vector<float>& out_stereo) {
        if (in_frames == 0) {
            out_stereo.clear();
            return;
        }
        if (is_passthrough()) {
            out_stereo.assign(in_stereo, in_stereo + in_frames * 2);
            return;
        }

        const size_t estimated = static_cast<size_t>(std::ceil(static_cast<double>(in_frames) / step_)) + 4;
        out_stereo.clear();
        out_stereo.reserve(estimated * 2);

        if (!has_prev_) {
            prev_l_ = in_stereo[0];
            prev_r_ = in_stereo[1];
            has_prev_ = true;
        }

        // Virtual stream starts at index -1 == (prev_l_, prev_r_), 0..in_frames-1 == in_stereo.
        while (phase_ < static_cast<double>(in_frames)) {
            const int64_t idx = static_cast<int64_t>(std::floor(phase_));
            const float frac = static_cast<float>(phase_ - static_cast<double>(idx));

            const float s0_l = (idx <= 0) ? prev_l_ : in_stereo[(idx - 1) * 2];
            const float s0_r = (idx <= 0) ? prev_r_ : in_stereo[(idx - 1) * 2 + 1];
            const float s1_l = in_stereo[std::min<size_t>(in_frames - 1, static_cast<size_t>(std::max<int64_t>(0, idx))) * 2];
            const float s1_r = in_stereo[std::min<size_t>(in_frames - 1, static_cast<size_t>(std::max<int64_t>(0, idx))) * 2 + 1];

            out_stereo.push_back(s0_l + (s1_l - s0_l) * frac);
            out_stereo.push_back(s0_r + (s1_r - s0_r) * frac);
            phase_ += step_;
        }

        phase_ -= static_cast<double>(in_frames);
        prev_l_ = in_stereo[(in_frames - 1) * 2];
        prev_r_ = in_stereo[(in_frames - 1) * 2 + 1];
    }

private:
    uint32_t src_rate_ = 48000;
    uint32_t dst_rate_ = 48000;
    double step_ = 1.0;
    double phase_ = 0.0;
    float prev_l_ = 0.0f;
    float prev_r_ = 0.0f;
    bool has_prev_ = false;
};

} // namespace multiaudio::dsp
