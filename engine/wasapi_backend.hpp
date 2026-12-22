#pragma once

#ifdef _WIN32

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_convert.hpp"
#include "audio_dsp.hpp"
#include "engine.hpp"
#include "models.hpp"

namespace multiaudio {

/// Windows 10/11 WASAPI real-time multi-device audio engine.
/// Captures the system mix via WASAPI loopback (preferring a virtual cable like VB-Cable
/// if installed, or falling back to the default playback endpoint with self-feedback protection),
/// runs every sample through our C++20 DSP core (click-free delay lines, smoothed volume/mute,
/// soft limiter, sync ping injection, RMS/peak metering), and feeds each selected output device
/// on its own lock-free MMCSS Pro Audio render thread.
class WasapiEngine : public IAudioEngine {
public:
    WasapiEngine();
    ~WasapiEngine() override;

    WasapiEngine(const WasapiEngine&) = delete;
    WasapiEngine& operator=(const WasapiEngine&) = delete;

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
        std::string endpoint_id;
        std::string description;
        std::unique_ptr<dsp::SpscRingBuffer<float>> ring;
        std::unique_ptr<dsp::ChannelProcessor> dsp;
        std::atomic<bool> stop_flag{false};
        std::atomic<uint64_t> dropped_blocks{0};
        std::atomic<uint64_t> underruns{0};
        std::thread render_thread;
    };

    void spawn_branch_locked(const AudioSink& sink, const DeviceConfig& cfg);
    void stop_branch(const std::shared_ptr<OutputBranch>& branch);
    void stop_all_branches();
    void capture_thread_loop(std::string capture_endpoint_id);
    void render_thread_loop(std::shared_ptr<OutputBranch> branch);

    mutable std::mutex mu_;
    bool wasapi_available_ = true;
    std::string status_message_ = "Ready (WASAPI)";
    std::atomic<bool> active_{false};
    std::atomic<bool> stop_requested_{false};

    std::string preset_key_ = "low";
    std::string default_sink_id_;
    std::string active_capture_id_;
    std::vector<AudioSink> sinks_;
    std::map<std::string, DeviceConfig> device_configs_;
    std::map<std::string, std::shared_ptr<OutputBranch>> branches_;

    dsp::SyncPingGenerator ping_gen_{kDefaultSampleRate};
    std::thread capture_thread_;

    std::atomic<uint64_t> frames_processed_{0};
    std::atomic<uint64_t> underruns_{0};
    std::atomic<uint64_t> total_dropped_blocks_{0};
    std::atomic<float> rms_l_{0.0f};
    std::atomic<float> rms_r_{0.0f};
    std::atomic<float> peak_l_{0.0f};
    std::atomic<float> peak_r_{0.0f};
};

} // namespace multiaudio

#endif // _WIN32
