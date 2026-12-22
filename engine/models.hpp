#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace multiaudio {

constexpr uint32_t kDefaultSampleRate = 48000;
constexpr uint32_t kDefaultChannels = 2;
constexpr uint32_t kDefaultBlockFrames = 256; // ~5.33 ms per DSP block at 48 kHz
constexpr uint32_t kMaxDelayMs = 1000;

enum class SinkKind {
    Bluetooth,
    Usb,
    Wired,
    Hdmi,
    Virtual,
    Unknown,
};

inline const char* sink_kind_key(SinkKind kind) {
    switch (kind) {
        case SinkKind::Bluetooth: return "bluetooth";
        case SinkKind::Usb: return "usb";
        case SinkKind::Wired: return "wired";
        case SinkKind::Hdmi: return "hdmi";
        case SinkKind::Virtual: return "virtual";
        default: return "unknown";
    }
}

inline const char* sink_kind_label(SinkKind kind) {
    switch (kind) {
        case SinkKind::Bluetooth: return "Bluetooth";
        case SinkKind::Usb: return "USB";
        case SinkKind::Wired: return "Wired";
        case SinkKind::Hdmi: return "HDMI";
        case SinkKind::Virtual: return "Virtual";
        default: return "Output";
    }
}

inline std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline std::string to_upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

inline int estimate_codec_latency_ms(SinkKind kind, const std::string& codec) {
    if (kind == SinkKind::Bluetooth && !codec.empty()) {
        const std::string norm = to_lower(codec);
        if (norm.find("lc3") != std::string::npos) return 35;
        if (norm.find("opus") != std::string::npos) return 40;
        if (norm.find("faststream") != std::string::npos) return 45;
        if (norm.find("aptx-ll") != std::string::npos || norm.find("aptx_ll") != std::string::npos) return 40;
        if (norm.find("aptx-adaptive") != std::string::npos || norm.find("aptx_adaptive") != std::string::npos) return 80;
        if (norm.find("aptx-hd") != std::string::npos || norm.find("aptx_hd") != std::string::npos) return 135;
        if (norm.find("aptx") != std::string::npos) return 120;
        if (norm.find("sbc-xq") != std::string::npos || norm.find("sbc_xq") != std::string::npos) return 130;
        if (norm.find("sbc") != std::string::npos) return 160;
        if (norm.find("aac") != std::string::npos) return 180;
        if (norm.find("ldac") != std::string::npos) return 190;
    }
    switch (kind) {
        case SinkKind::Wired: return 10;
        case SinkKind::Usb: return 15;
        case SinkKind::Hdmi: return 40;
        case SinkKind::Bluetooth: return 160;
        case SinkKind::Virtual: return 15;
        default: return 20;
    }
}

struct LatencyPreset {
    std::string key;
    std::string label;
    std::string description;
    int stream_latency_ms;
    int quantum; // 0 = auto
    uint32_t block_frames;
};

inline const std::vector<LatencyPreset>& latency_presets() {
    static const std::vector<LatencyPreset> kPresets = {
        {"ultra", "Ultra-Low", "~10 ms buffer (quantum 128) — best for wired/USB", 10, 128, 128},
        {"low", "Low", "~20 ms buffer (quantum 256) — great default for mixed setups", 20, 256, 256},
        {"balanced", "Balanced", "~40 ms buffer (quantum 512) — solid for multi-Bluetooth", 40, 512, 512},
        {"auto", "Auto", "PipeWire manages buffer size automatically", 30, 0, 256},
    };
    return kPresets;
}

inline const LatencyPreset& get_preset(const std::string& key) {
    for (const auto& p : latency_presets()) {
        if (p.key == key) return p;
    }
    return latency_presets()[1]; // "low"
}

struct AudioSink {
    int node_id = -1;
    int serial = -1;
    std::string name;
    std::string description;
    SinkKind kind = SinkKind::Unknown;
    std::string codec;
    int channels = 2;
    bool is_default = false;
    bool is_virtual = false;
    std::string active_state = "idle";

    int estimated_latency_ms() const {
        return estimate_codec_latency_ms(kind, codec);
    }

    std::string badge_text() const {
        std::string base = sink_kind_label(kind);
        if (!codec.empty()) {
            base += " · " + to_upper(codec);
        }
        return base;
    }
};

struct DeviceConfig {
    bool enabled = false;
    int delay_ms = 0;
    float volume = 1.0f; // 0.0 - 1.5
    bool muted = false;
};

inline std::map<std::string, int> compute_auto_align_delays(const std::vector<AudioSink>& sinks) {
    std::map<std::string, int> result;
    if (sinks.empty()) return result;
    int slowest = 0;
    for (const auto& s : sinks) {
        slowest = std::max(slowest, s.estimated_latency_ms());
    }
    for (const auto& s : sinks) {
        result[s.name] = std::max(0, slowest - s.estimated_latency_ms());
    }
    return result;
}

struct DspTelemetry {
    uint64_t frames_processed = 0;
    uint64_t underruns = 0;
    uint64_t dropped_blocks = 0;
    float master_rms_l = 0.0f;
    float master_rms_r = 0.0f;
    float master_peak_l = 0.0f;
    float master_peak_r = 0.0f;
    uint32_t sample_rate = kDefaultSampleRate;
    uint32_t block_frames = kDefaultBlockFrames;
};

} // namespace multiaudio
