#ifndef _WIN32

#include "pipewire_backend.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "json.hpp"

namespace multiaudio {
namespace {

std::string spa_quote(const std::string& val) {
    std::string out = "\"";
    for (char c : val) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool run_command_capture(const std::vector<std::string>& args, std::string& stdout_out, std::string& stderr_out, int& exit_code) {
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        if (err_pipe[0] >= 0) { close(err_pipe[0]); close(err_pipe[1]); }
        stderr_out = "pipe() failed";
        exit_code = -1;
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        stderr_out = "fork() failed";
        exit_code = -1;
        return false;
    }

    if (pid == 0) {
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);

        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }

    close(out_pipe[1]);
    close(err_pipe[1]);

    stdout_out.clear();
    stderr_out.clear();

    pollfd fds[2];
    fds[0] = {out_pipe[0], POLLIN, 0};
    fds[1] = {err_pipe[0], POLLIN, 0};
    char buf[4096];
    int open_count = 2;
    while (open_count > 0) {
        int rc = poll(fds, 2, 4000);
        if (rc <= 0) {
            if (rc < 0 && errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0) continue;
            if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t n = read(fds[i].fd, buf, sizeof(buf));
                if (n > 0) {
                    if (i == 0) stdout_out.append(buf, static_cast<size_t>(n));
                    else stderr_out.append(buf, static_cast<size_t>(n));
                } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                    --open_count;
                }
            }
        }
    }
    if (fds[0].fd >= 0) close(fds[0].fd);
    if (fds[1].fd >= 0) close(fds[1].fd);

    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
        return exit_code == 0;
    }
    exit_code = -1;
    return false;
}

void terminate_child(pid_t& pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    for (int i = 0; i < 15; ++i) {
        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || r < 0) {
            pid = -1;
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    pid = -1;
}

SinkKind classify_sink(const JsonValue& props, const JsonValue& dev_props) {
    const std::string node_name = to_lower(props.at_or_null("node.name").as_string());
    const std::string factory = to_lower(props.at_or_null("factory.name").as_string());
    const std::string bus = to_lower(dev_props.at_or_null("device.bus").as_string_or(
        props.at_or_null("device.bus").as_string()));
    const std::string desc = to_lower(props.at_or_null("node.description").as_string());
    const std::string icon = to_lower(props.at_or_null("device.icon-name").as_string_or(
        dev_props.at_or_null("device.icon-name").as_string()));
    const std::string prof = to_lower(props.at_or_null("device.profile.description").as_string());

    if (factory == "support.null-audio-sink" || node_name == kVirtualSinkName) {
        return SinkKind::Virtual;
    }
    if (bus == "bluetooth" || node_name.rfind("bluez_output.", 0) == 0 || icon.find("bluetooth") != std::string::npos) {
        return SinkKind::Bluetooth;
    }
    if (node_name.find("hdmi") != std::string::npos || prof.find("hdmi") != std::string::npos ||
        prof.find("displayport") != std::string::npos || desc.find("hdmi") != std::string::npos) {
        return SinkKind::Hdmi;
    }
    if (bus == "usb" || node_name.find("usb") != std::string::npos) {
        return SinkKind::Usb;
    }
    if (props.at_or_null("node.virtual").as_bool(false)) {
        return SinkKind::Virtual;
    }
    if (node_name.rfind("alsa_output.", 0) == 0 || bus == "pci") {
        return SinkKind::Wired;
    }
    return SinkKind::Unknown;
}

std::string extract_bt_codec(const JsonValue& node_props, const JsonValue* dev_obj) {
    if (const auto* c = node_props.get("api.bluez5.codec"); c && c->is_string()) {
        return c->as_string();
    }
    if (!dev_obj) return "";
    const auto& dev_info = dev_obj->at_or_null("info");
    const auto& dev_props = dev_info.at_or_null("props");
    if (const auto* c = dev_props.get("api.bluez5.codec"); c && c->is_string()) {
        return c->as_string();
    }
    const auto& profiles = dev_info.at_or_null("params").at_or_null("Profile").as_array();
    for (const auto& p : profiles) {
        const std::string pname = to_lower(p.at_or_null("name").as_string());
        const auto pos = pname.find("a2dp-sink-");
        if (pos != std::string::npos) {
            return pname.substr(pos + 10);
        }
    }
    return "";
}

int sink_sort_rank(SinkKind kind) {
    switch (kind) {
        case SinkKind::Bluetooth: return 0;
        case SinkKind::Usb: return 1;
        case SinkKind::Wired: return 2;
        case SinkKind::Hdmi: return 3;
        case SinkKind::Unknown: return 4;
        case SinkKind::Virtual: return 5;
    }
    return 4;
}

} // namespace

bool parse_pw_dump_json(const std::string& raw_json, ParsedGraph& out, std::string& err) {
    JsonValue root;
    if (!parse_json(raw_json, root, err)) {
        return false;
    }
    if (!root.is_array()) {
        err = "pw-dump JSON root is not an array";
        return false;
    }

    std::map<int, const JsonValue*> devices;
    out.default_sink_name.clear();
    out.sinks.clear();

    for (const auto& obj : root.as_array()) {
        const std::string type = obj.at_or_null("type").as_string();
        if (type == "PipeWire:Interface:Device") {
            if (const auto* id = obj.get("id"); id && id->is_number()) {
                devices[id->as_int()] = &obj;
            }
        } else if (type == "PipeWire:Interface:Metadata") {
            if (obj.at_or_null("props").at_or_null("metadata.name").as_string() == "default") {
                for (const auto& entry : obj.at_or_null("metadata").as_array()) {
                    if (entry.at_or_null("key").as_string() == "default.audio.sink") {
                        const std::string name = entry.at_or_null("value").at_or_null("name").as_string();
                        if (!name.empty()) {
                            out.default_sink_name = name;
                        }
                    }
                }
            }
        }
    }

    for (const auto& obj : root.as_array()) {
        if (obj.at_or_null("type").as_string() != "PipeWire:Interface:Node") continue;
        const auto& info = obj.at_or_null("info");
        const auto& props = info.at_or_null("props");
        if (props.at_or_null("media.class").as_string() != "Audio/Sink") continue;

        const std::string node_name = props.at_or_null("node.name").as_string();
        const int node_id = obj.at_or_null("id").as_int(-1);
        if (node_name.empty() || node_id < 0) continue;

        const JsonValue* dev_obj = nullptr;
        const auto* dev_id_val = props.get("device.id");
        if (dev_id_val && (dev_id_val->is_number() || dev_id_val->is_string())) {
            int dev_id = dev_id_val->is_number()
                ? dev_id_val->as_int(-1)
                : std::atoi(dev_id_val->as_string().c_str());
            auto it = devices.find(dev_id);
            if (it != devices.end()) dev_obj = it->second;
        }
        const JsonValue empty_obj;
        const auto& dev_props = dev_obj
            ? dev_obj->at_or_null("info").at_or_null("props")
            : empty_obj;

        AudioSink sink;
        sink.node_id = node_id;
        sink.serial = props.at_or_null("object.serial").as_int(node_id);
        sink.name = node_name;
        sink.kind = classify_sink(props, dev_props);
        sink.is_virtual = (sink.kind == SinkKind::Virtual || node_name == kVirtualSinkName);
        if (sink.kind == SinkKind::Bluetooth) {
            sink.codec = extract_bt_codec(props, dev_obj);
        }
        sink.description = props.at_or_null("node.description").as_string();
        if (sink.description.empty()) sink.description = props.at_or_null("node.nick").as_string();
        if (sink.description.empty()) sink.description = dev_props.at_or_null("device.description").as_string();
        if (sink.description.empty()) sink.description = node_name;
        sink.channels = props.at_or_null("audio.channels").as_int(2);
        sink.is_default = (!out.default_sink_name.empty() && node_name == out.default_sink_name);
        sink.active_state = info.at_or_null("state").as_string_or("idle");
        out.sinks.push_back(std::move(sink));
    }

    std::sort(out.sinks.begin(), out.sinks.end(), [](const AudioSink& a, const AudioSink& b) {
        const int ra = sink_sort_rank(a.kind);
        const int rb = sink_sort_rank(b.kind);
        if (ra != rb) return ra < rb;
        return to_lower(a.description) < to_lower(b.description);
    });
    return true;
}

PipeWireEngine::PipeWireEngine() {
    std::signal(SIGPIPE, SIG_IGN);
}

PipeWireEngine::~PipeWireEngine() {
    stop();
}

bool PipeWireEngine::refresh_devices() {
    std::string stdout_out;
    std::string stderr_out;
    int rc = 0;
    if (!run_command_capture({"pw-dump"}, stdout_out, stderr_out, rc)) {
        std::lock_guard<std::mutex> lk(mu_);
        pipewire_available_ = false;
        status_message_ = stderr_out.empty()
            ? "Could not connect to PipeWire daemon (run inside your desktop session)"
            : stderr_out;
        return false;
    }

    ParsedGraph parsed;
    std::string err;
    if (!parse_pw_dump_json(stdout_out, parsed, err)) {
        std::lock_guard<std::mutex> lk(mu_);
        pipewire_available_ = false;
        status_message_ = "Failed to parse pw-dump: " + err;
        return false;
    }

    std::lock_guard<std::mutex> lk(mu_);
    pipewire_available_ = true;
    current_default_sink_ = parsed.default_sink_name;
    sinks_.clear();
    for (const auto& s : parsed.sinks) {
        if (!s.is_virtual) {
            sinks_.push_back(s);
            if (device_configs_.find(s.name) == device_configs_.end()) {
                device_configs_[s.name] = DeviceConfig{};
            }
        }
    }
    status_message_ = active_.load() ? "C++ DSP engine streaming" : "Ready";
    return true;
}

void PipeWireEngine::ensure_virtual_sink(std::string& err) {
    std::string out, e;
    int rc = 0;
    const std::string props =
        "{ factory.name=support.null-audio-sink "
        "node.name=" + spa_quote(kVirtualSinkName) + " "
        "node.description=" + spa_quote(kVirtualSinkDesc) + " "
        "media.class=Audio/Sink "
        "object.linger=true "
        "audio.channels=2 "
        "audio.position=[FL FR] "
        "monitor.channel-volumes=true "
        "monitor.passthrough=true }";

    // Check if it already exists first.
    if (run_command_capture({"pw-dump"}, out, e, rc)) {
        ParsedGraph g;
        std::string perr;
        if (parse_pw_dump_json(out, g, perr)) {
            for (const auto& s : g.sinks) {
                if (s.name == kVirtualSinkName) return;
            }
        }
    }

    if (!run_command_capture({"pw-cli", "create-node", "adapter", props}, out, e, rc)) {
        err = "Failed to create virtual sink: " + (e.empty() ? out : e);
        return;
    }

    for (int i = 0; i < 15; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        if (run_command_capture({"pw-dump"}, out, e, rc)) {
            ParsedGraph g;
            std::string perr;
            if (parse_pw_dump_json(out, g, perr)) {
                for (const auto& s : g.sinks) {
                    if (s.name == kVirtualSinkName) return;
                }
            }
        }
    }
    err = "Virtual sink did not appear in PipeWire graph";
}

void PipeWireEngine::destroy_virtual_sink() {
    std::string out, e;
    int rc = 0;
    if (!run_command_capture({"pw-dump"}, out, e, rc)) return;
    ParsedGraph g;
    std::string perr;
    if (!parse_pw_dump_json(out, g, perr)) return;
    for (const auto& s : g.sinks) {
        if (s.name == kVirtualSinkName) {
            run_command_capture({"pw-cli", "destroy", std::to_string(s.node_id)}, out, e, rc);
        }
    }
}

void PipeWireEngine::set_default_sink(int node_id) {
    std::string out, e;
    int rc = 0;
    run_command_capture({"wpctl", "set-default", std::to_string(node_id)}, out, e, rc);
}

void PipeWireEngine::restore_default_sink() {
    if (previous_default_sink_.empty()) return;
    std::string out, e;
    int rc = 0;
    if (!run_command_capture({"pw-dump"}, out, e, rc)) return;
    ParsedGraph g;
    std::string perr;
    if (!parse_pw_dump_json(out, g, perr)) return;
    for (const auto& s : g.sinks) {
        if (s.name == previous_default_sink_) {
            set_default_sink(s.node_id);
            return;
        }
    }
}

void PipeWireEngine::set_quantum(int quantum) {
    std::string out, e;
    int rc = 0;
    run_command_capture(
        {"pw-metadata", "-n", "settings", "0", "clock.force-quantum", std::to_string(std::max(0, quantum))},
        out, e, rc
    );
}

void PipeWireEngine::spawn_capture_locked(std::string& err) {
    stop_capture_locked();
    int pfd[2] = {-1, -1};
    if (pipe(pfd) != 0) {
        err = "Failed to create capture pipe";
        return;
    }

    const auto& preset = get_preset(preset_key_);
    const std::string latency_arg = std::to_string(preset.stream_latency_ms) + "ms";
    const std::string cap_props = "{ stream.capture.sink=true node.passive=true }";

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        err = "Failed to fork pw-record";
        return;
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pfd[0]);
        close(pfd[1]);
        execlp(
            "pw-record", "pw-record",
            "--target", kVirtualSinkName,
            "--rate", std::to_string(kDefaultSampleRate).c_str(),
            "--channels", std::to_string(kDefaultChannels).c_str(),
            "--format", "f32",
            "--latency", latency_arg.c_str(),
            "-P", cap_props.c_str(),
            "-",
            nullptr
        );
        _exit(127);
    }

    close(pfd[1]);
    capture_pid_ = pid;
    capture_read_fd_ = pfd[0];
}

void PipeWireEngine::stop_capture_locked() {
    if (capture_read_fd_ >= 0) {
        close(capture_read_fd_);
        capture_read_fd_ = -1;
    }
    terminate_child(capture_pid_);
}

void PipeWireEngine::spawn_branch_locked(const AudioSink& sink, const DeviceConfig& cfg) {
    stop_branch_locked(sink.name);
    int pfd[2] = {-1, -1};
    if (pipe(pfd) != 0) return;

    const auto& preset = get_preset(preset_key_);
    const std::string latency_arg = std::to_string(preset.stream_latency_ms) + "ms";
    const std::string play_props = "{ media.name=" + spa_quote("MultiAudio -> " + sink.description) + " }";

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid == 0) {
        dup2(pfd[0], STDIN_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pfd[0]);
        close(pfd[1]);
        execlp(
            "pw-play", "pw-play",
            "--target", sink.name.c_str(),
            "--rate", std::to_string(kDefaultSampleRate).c_str(),
            "--channels", std::to_string(kDefaultChannels).c_str(),
            "--format", "f32",
            "--latency", latency_arg.c_str(),
            "-P", play_props.c_str(),
            "-",
            nullptr
        );
        _exit(127);
    }

    close(pfd[0]);
    // Set non-blocking so one slow Bluetooth link can never stall the whole DSP loop.
    int flags = fcntl(pfd[1], F_GETFL, 0);
    if (flags >= 0) {
        fcntl(pfd[1], F_SETFL, flags | O_NONBLOCK);
    }

    auto branch = std::make_shared<OutputBranch>();
    branch->sink_name = sink.name;
    branch->description = sink.description;
    branch->pid = pid;
    branch->write_fd = pfd[1];
    branch->dsp = std::make_unique<dsp::ChannelProcessor>(kDefaultSampleRate, kMaxDelayMs);
    branch->dsp->set_delay_ms(cfg.delay_ms);
    branch->dsp->set_volume(cfg.volume);
    branch->dsp->set_mute(cfg.muted);
    branch->dsp->reset();
    branch->scratch_buf.resize(1024 * kDefaultChannels, 0.0f);
    branches_[sink.name] = std::move(branch);
}

void PipeWireEngine::stop_branch_locked(const std::string& sink_name) {
    auto it = branches_.find(sink_name);
    if (it == branches_.end()) return;
    auto branch = it->second;
    branches_.erase(it);
    if (branch->write_fd >= 0) {
        close(branch->write_fd);
        branch->write_fd = -1;
    }
    terminate_child(branch->pid);
}

void PipeWireEngine::stop_all_branches_locked() {
    std::vector<std::string> names;
    names.reserve(branches_.size());
    for (const auto& kv : branches_) names.push_back(kv.first);
    for (const auto& name : names) stop_branch_locked(name);
}

bool PipeWireEngine::start(std::string& err) {
    refresh_devices();
    std::lock_guard<std::mutex> lk(mu_);
    if (!pipewire_available_) {
        err = status_message_;
        return false;
    }
    if (active_.load()) {
        return true;
    }

    if (!current_default_sink_.empty() && current_default_sink_ != kVirtualSinkName) {
        previous_default_sink_ = current_default_sink_;
    }

    const auto& preset = get_preset(preset_key_);
    set_quantum(preset.quantum);

    ensure_virtual_sink(err);
    if (!err.empty()) {
        return false;
    }

    // Set the virtual sink as system default so all apps route into our C++ engine.
    std::string out, e;
    int rc = 0;
    if (run_command_capture({"pw-dump"}, out, e, rc)) {
        ParsedGraph g;
        std::string perr;
        if (parse_pw_dump_json(out, g, perr)) {
            for (const auto& s : g.sinks) {
                if (s.name == kVirtualSinkName) {
                    set_default_sink(s.node_id);
                    break;
                }
            }
        }
    }

    spawn_capture_locked(err);
    if (!err.empty()) {
        restore_default_sink();
        destroy_virtual_sink();
        return false;
    }

    for (const auto& sink : sinks_) {
        const auto& cfg = device_configs_[sink.name];
        if (cfg.enabled) {
            spawn_branch_locked(sink, cfg);
        }
    }

    frames_processed_.store(0);
    underruns_.store(0);
    total_dropped_blocks_.store(0);
    stop_requested_.store(false);
    active_.store(true);
    status_message_ = "C++ DSP engine streaming";
    dsp_thread_ = std::thread(&PipeWireEngine::dsp_thread_loop, this);
    return true;
}

void PipeWireEngine::stop() {
    if (!active_.load() && !dsp_thread_.joinable()) {
        return;
    }
    stop_requested_.store(true);
    active_.store(false);

    if (dsp_thread_.joinable()) {
        dsp_thread_.join();
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_capture_locked();
        stop_all_branches_locked();
        set_quantum(0);
        restore_default_sink();
        destroy_virtual_sink();
        status_message_ = "Stopped — default output restored";
    }
    rms_l_.store(0.0f);
    rms_r_.store(0.0f);
    peak_l_.store(0.0f);
    peak_r_.store(0.0f);
}

void PipeWireEngine::dsp_thread_loop() {
    const uint32_t block_frames = get_preset(preset_key_).block_frames;
    const size_t block_bytes = static_cast<size_t>(block_frames) * kDefaultChannels * sizeof(float);
    std::vector<uint8_t> raw_buf(block_bytes, 0);
    std::vector<float> float_buf(static_cast<size_t>(block_frames) * kDefaultChannels, 0.0f);

    while (!stop_requested_.load(std::memory_order_acquire)) {
        int cap_fd = -1;
        std::vector<std::shared_ptr<OutputBranch>> active_branches;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cap_fd = capture_read_fd_;
            active_branches.reserve(branches_.size());
            for (const auto& kv : branches_) {
                active_branches.push_back(kv.second);
            }
        }

        if (cap_fd < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // Wait up to 20 ms for a full stereo block from pw-record.
        size_t got = 0;
        while (got < block_bytes && !stop_requested_.load(std::memory_order_acquire)) {
            pollfd pfd{cap_fd, POLLIN, 0};
            int prc = poll(&pfd, 1, 20);
            if (prc == 0) {
                // Keep sync ping alive even when no app is sending audio.
                break;
            }
            if (prc < 0) {
                if (errno == EINTR) continue;
                underruns_.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            ssize_t n = read(cap_fd, raw_buf.data() + got, block_bytes - got);
            if (n > 0) {
                got += static_cast<size_t>(n);
            } else if (n == 0) {
                underruns_.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                break;
            } else if (errno != EAGAIN && errno != EINTR) {
                underruns_.fetch_add(1, std::memory_order_relaxed);
                break;
            }
        }

        if (got == 0) {
            if (ping_gen_.is_playing()) {
                std::fill(float_buf.begin(), float_buf.end(), 0.0f);
                got = block_bytes;
            } else {
                // Decay level meters smoothly when idle.
                rms_l_.store(rms_l_.load() * 0.8f);
                rms_r_.store(rms_r_.load() * 0.8f);
                peak_l_.store(peak_l_.load() * 0.8f);
                peak_r_.store(peak_r_.load() * 0.8f);
                continue;
            }
        } else {
            const size_t full_bytes = (got / (kDefaultChannels * sizeof(float))) * (kDefaultChannels * sizeof(float));
            std::memcpy(float_buf.data(), raw_buf.data(), full_bytes);
            if (full_bytes < block_bytes) {
                std::fill(float_buf.begin() + (full_bytes / sizeof(float)), float_buf.end(), 0.0f);
            }
        }

        // Mix crisp sync calibration click right onto the master bus before splitting.
        ping_gen_.mix_into_stereo(float_buf.data(), block_frames);

        // Update live stereo meter atomically for the web UI.
        const auto lvl = dsp::compute_stereo_level(float_buf.data(), block_frames);
        rms_l_.store(lvl.rms_l, std::memory_order_relaxed);
        rms_r_.store(lvl.rms_r, std::memory_order_relaxed);
        peak_l_.store(lvl.peak_l, std::memory_order_relaxed);
        peak_r_.store(lvl.peak_r, std::memory_order_relaxed);

        // Fan out through each device's independent C++ delay line + smoothed gain + soft limiter.
        for (const auto& br : active_branches) {
            if (!br || !br->dsp || br->write_fd < 0) continue;
            if (br->scratch_buf.size() < float_buf.size()) {
                br->scratch_buf.resize(float_buf.size());
            }
            br->dsp->process_stereo(float_buf.data(), br->scratch_buf.data(), block_frames);

            const ssize_t expected = static_cast<ssize_t>(block_bytes);
            ssize_t written = write(br->write_fd, br->scratch_buf.data(), block_bytes);
            if (written < expected) {
                if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    br->dropped_blocks.fetch_add(1, std::memory_order_relaxed);
                    total_dropped_blocks_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        frames_processed_.fetch_add(block_frames, std::memory_order_relaxed);
    }
}

bool PipeWireEngine::set_device_enabled(const std::string& sink_name, bool enabled, std::string& err) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& cfg = device_configs_[sink_name];
    cfg.enabled = enabled;
    if (!active_.load()) return true;

    if (!enabled) {
        stop_branch_locked(sink_name);
        return true;
    }

    for (const auto& sink : sinks_) {
        if (sink.name == sink_name) {
            spawn_branch_locked(sink, cfg);
            return true;
        }
    }
    err = "Device not currently connected: " + sink_name;
    return false;
}

void PipeWireEngine::set_device_delay(const std::string& sink_name, int delay_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    const int clamped = std::clamp(delay_ms, 0, static_cast<int>(kMaxDelayMs));
    device_configs_[sink_name].delay_ms = clamped;
    auto it = branches_.find(sink_name);
    if (it != branches_.end() && it->second->dsp) {
        // LIVE click-free delay update inside C++ DSP — zero process restarts!
        it->second->dsp->set_delay_ms(clamped);
    }
}

void PipeWireEngine::set_device_volume(const std::string& sink_name, float volume) {
    std::lock_guard<std::mutex> lk(mu_);
    const float clamped = std::clamp(volume, 0.0f, 1.5f);
    device_configs_[sink_name].volume = clamped;
    auto it = branches_.find(sink_name);
    if (it != branches_.end() && it->second->dsp) {
        it->second->dsp->set_volume(clamped);
    }
}

void PipeWireEngine::set_device_mute(const std::string& sink_name, bool muted) {
    std::lock_guard<std::mutex> lk(mu_);
    device_configs_[sink_name].muted = muted;
    auto it = branches_.find(sink_name);
    if (it != branches_.end() && it->second->dsp) {
        it->second->dsp->set_mute(muted);
    }
}

void PipeWireEngine::set_preset(const std::string& preset_key) {
    std::lock_guard<std::mutex> lk(mu_);
    preset_key_ = get_preset(preset_key).key;
    if (active_.load()) {
        set_quantum(get_preset(preset_key_).quantum);
    }
}

void PipeWireEngine::select_all() {
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& sink : sinks_) {
        auto& cfg = device_configs_[sink.name];
        cfg.enabled = true;
        if (active_.load() && branches_.find(sink.name) == branches_.end()) {
            spawn_branch_locked(sink, cfg);
        }
    }
}

std::map<std::string, int> PipeWireEngine::auto_align_enabled() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<AudioSink> enabled_sinks;
    for (const auto& s : sinks_) {
        if (device_configs_[s.name].enabled) {
            enabled_sinks.push_back(s);
        }
    }
    auto delays = compute_auto_align_delays(enabled_sinks);
    for (const auto& kv : delays) {
        device_configs_[kv.first].delay_ms = kv.second;
        auto it = branches_.find(kv.first);
        if (it != branches_.end() && it->second->dsp) {
            it->second->dsp->set_delay_ms(kv.second);
        }
    }
    return delays;
}

void PipeWireEngine::trigger_sync_ping() {
    ping_gen_.trigger();
}

DspTelemetry PipeWireEngine::telemetry() const {
    DspTelemetry t;
    t.frames_processed = frames_processed_.load(std::memory_order_relaxed);
    t.underruns = underruns_.load(std::memory_order_relaxed);
    t.dropped_blocks = total_dropped_blocks_.load(std::memory_order_relaxed);
    t.master_rms_l = rms_l_.load(std::memory_order_relaxed);
    t.master_rms_r = rms_r_.load(std::memory_order_relaxed);
    t.master_peak_l = peak_l_.load(std::memory_order_relaxed);
    t.master_peak_r = peak_r_.load(std::memory_order_relaxed);
    t.sample_rate = kDefaultSampleRate;
    t.block_frames = get_preset(preset_key_).block_frames;
    return t;
}

std::string PipeWireEngine::state_json() {
    std::lock_guard<std::mutex> lk(mu_);
    const auto t = telemetry();
    std::ostringstream oss;
    oss << "{";
    oss << "\"available\":" << (pipewire_available_ ? "true" : "false") << ",";
    oss << "\"active\":" << (active_.load() ? "true" : "false") << ",";
    oss << "\"message\":" << json_quote(status_message_) << ",";
    oss << "\"preset\":" << json_quote(preset_key_) << ",";
    oss << "\"default_sink\":" << json_quote(current_default_sink_) << ",";
    oss << "\"engine\":\"C++20 Real-Time DSP\",";
    oss << "\"telemetry\":{";
    oss << "\"sample_rate\":" << t.sample_rate << ",";
    oss << "\"block_frames\":" << t.block_frames << ",";
    oss << "\"frames_processed\":" << t.frames_processed << ",";
    oss << "\"underruns\":" << t.underruns << ",";
    oss << "\"dropped_blocks\":" << t.dropped_blocks << ",";
    oss << "\"rms_l\":" << t.master_rms_l << ",";
    oss << "\"rms_r\":" << t.master_rms_r << ",";
    oss << "\"peak_l\":" << t.master_peak_l << ",";
    oss << "\"peak_r\":" << t.master_peak_r;
    oss << "},";
    oss << "\"presets\":[";
    const auto& presets = latency_presets();
    for (size_t i = 0; i < presets.size(); ++i) {
        if (i > 0) oss << ",";
        oss << "{\"key\":" << json_quote(presets[i].key)
            << ",\"label\":" << json_quote(presets[i].label)
            << ",\"description\":" << json_quote(presets[i].description)
            << ",\"latency_ms\":" << presets[i].stream_latency_ms << "}";
    }
    oss << "],";
    oss << "\"devices\":[";
    for (size_t i = 0; i < sinks_.size(); ++i) {
        if (i > 0) oss << ",";
        const auto& s = sinks_[i];
        const auto& cfg = device_configs_[s.name];
        const auto br_it = branches_.find(s.name);
        const bool streaming = (br_it != branches_.end());
        const uint64_t dropped = streaming ? br_it->second->dropped_blocks.load(std::memory_order_relaxed) : 0;
        oss << "{";
        oss << "\"node_id\":" << s.node_id << ",";
        oss << "\"name\":" << json_quote(s.name) << ",";
        oss << "\"description\":" << json_quote(s.description) << ",";
        oss << "\"kind\":" << json_quote(sink_kind_key(s.kind)) << ",";
        oss << "\"badge\":" << json_quote(s.badge_text()) << ",";
        oss << "\"codec\":" << json_quote(s.codec) << ",";
        oss << "\"estimated_latency_ms\":" << s.estimated_latency_ms() << ",";
        oss << "\"is_default\":" << (s.is_default ? "true" : "false") << ",";
        oss << "\"enabled\":" << (cfg.enabled ? "true" : "false") << ",";
        oss << "\"streaming\":" << (streaming ? "true" : "false") << ",";
        oss << "\"delay_ms\":" << cfg.delay_ms << ",";
        oss << "\"volume\":" << cfg.volume << ",";
        oss << "\"muted\":" << (cfg.muted ? "true" : "false") << ",";
        oss << "\"dropped_blocks\":" << dropped;
        oss << "}";
    }
    oss << "]}";
    return oss.str();
}

} // namespace multiaudio

#endif // !_WIN32
