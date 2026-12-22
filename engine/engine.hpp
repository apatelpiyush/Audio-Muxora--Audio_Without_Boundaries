#pragma once

#include <map>
#include <string>

#include "models.hpp"

namespace multiaudio {

/// Cross-platform audio router interface implemented by:
///  - PipeWireEngine on Linux (engine/pipewire_backend.hpp)
///  - WasapiEngine   on Windows (engine/wasapi_backend.hpp)
class IAudioEngine {
public:
    virtual ~IAudioEngine() = default;

    virtual bool refresh_devices() = 0;
    virtual bool start(std::string& err) = 0;
    virtual void stop() = 0;

    virtual bool set_device_enabled(const std::string& sink_name, bool enabled, std::string& err) = 0;
    virtual void set_device_delay(const std::string& sink_name, int delay_ms) = 0;
    virtual void set_device_volume(const std::string& sink_name, float volume) = 0;
    virtual void set_device_mute(const std::string& sink_name, bool muted) = 0;
    virtual void set_preset(const std::string& preset_key) = 0;
    virtual void select_all() = 0;
    virtual std::map<std::string, int> auto_align_enabled() = 0;
    virtual void trigger_sync_ping() = 0;

    virtual std::string state_json() = 0;
    virtual DspTelemetry telemetry() const = 0;
    virtual bool is_active() const = 0;
};

} // namespace multiaudio
