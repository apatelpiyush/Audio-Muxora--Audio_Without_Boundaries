#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_dsp.hpp"
#include "engine.hpp"
#include "models.hpp"

namespace multiaudio {

constexpr const char* kVirtualSinkName = "multiaudio_virtual_bus";
constexpr const char* kVirtualSinkDesc = "MultiAudio C++ Engine";

struct ParsedGraph {
    std::vector<AudioSink> sinks;
    std::string default_sink_name;
};

/// Pure parser for `pw-dump` JSON output (unit-testable offline).
bool parse_pw_dump_json(const std::string& raw_json, ParsedGraph& out, std::string& err);

/// Linux PipeWire real-time audio router engine.
/// Captures raw float32 stereo PCM from a virtual PipeWire sink via `pw-record`,
/// runs every sample through our C++20 DSP pipeline (click-free delay lines,
/// smoothed gain/mute, soft limiter, sync-ping injection, RMS/peak meters),
/// and fans out asynchronously via non-blocking pipes to per-device `pw-play` streams.
class PipeWireEngine : public IAudioEngine {
public:
    PipeWireEngine();
    ~PipeWireEngine() override;

    PipeWireEngine(const PipeWireEngine&) = delete;
    PipeWireEngine& operator=(const PipeWireEngine&) = delete;

    bool refresh_devices() override;
    bool start(std::string& err) override;
    void stop() override;

    bool set_device_enabled(const std::string& sink_name, bool enabled, std::string& err) override;
    void set_device_delay(const std::string& sink_name, int delay_ms) override;
    void set_device_volume(const std::string& sink_name, float volume) override;
    void set_device_mute(const std::string& sink_name, bool muted) override;
    void set_preset(const std::string& preset_key) override;
    void select_all() override;
    std::map<std::string, int> auto_align_enabled() override;
    void trigger_sync_ping() override;

    std::string state_json() override;
    DspTelemetry telemetry() const override;
    bool is_active() const override { return active_.load(std::memory_order_acquire); }

private:
    struct OutputBranch {
        std::string sink_name;
        std::string description;
        pid_t pid = -1;
        int write_fd = -1;
        std::unique_ptr<dsp::ChannelProcessor> dsp;
        std::vector<float> scratch_buf;
        std::atomic<uint64_t> dropped_blocks{0};
    };

    void spawn_capture_locked(std::string& err);
    void stop_capture_locked();
    void spawn_branch_locked(const AudioSink& sink, const DeviceConfig& cfg);
    void stop_branch_locked(const std::string& sink_name);
    void stop_all_branches_locked();

    void ensure_virtual_sink(std::string& err);
    void destroy_virtual_sink();
    void set_default_sink(int node_id);
    void restore_default_sink();
    void set_quantum(int quantum);
    void dsp_thread_loop();

    mutable std::mutex mu_;
    bool pipewire_available_ = false;
    std::string status_message_ = "Initializing...";
    std::atomic<bool> active_{false};
    std::atomic<bool> stop_requested_{false};

    std::string preset_key_ = "low";
    std::string previous_default_sink_;
    std::string current_default_sink_;
    std::vector<AudioSink> sinks_;
    std::map<std::string, DeviceConfig> device_configs_;
    std::map<std::string, std::shared_ptr<OutputBranch>> branches_;

    pid_t capture_pid_ = -1;
    int capture_read_fd_ = -1;

    dsp::SyncPingGenerator ping_gen_{kDefaultSampleRate};
    std::thread dsp_thread_;

    std::atomic<uint64_t> frames_processed_{0};
    std::atomic<uint64_t> underruns_{0};
    std::atomic<uint64_t> total_dropped_blocks_{0};
    std::atomic<float> rms_l_{0.0f};
    std::atomic<float> rms_r_{0.0f};
    std::atomic<float> peak_l_{0.0f};
    std::atomic<float> peak_r_{0.0f};
};

} // namespace multiaudio
