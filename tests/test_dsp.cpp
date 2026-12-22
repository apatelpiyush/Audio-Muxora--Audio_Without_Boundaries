#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "audio_dsp.hpp"
#include "json.hpp"
#include "models.hpp"
#include "pipewire_backend.hpp"

using namespace multiaudio;

static void test_spsc_ring_buffer() {
    dsp::SpscRingBuffer<float> rb(16); // rounds up to 64
    std::vector<float> in(50);
    for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<float>(i);

    assert(rb.push(in.data(), in.size()) == 50);
    assert(rb.available_read() == 50);

    std::vector<float> out(50, -1.0f);
    assert(rb.pop(out.data(), 30) == 30);
    for (size_t i = 0; i < 30; ++i) assert(out[i] == static_cast<float>(i));

    // Push more to force wraparound past capacity boundary.
    assert(rb.push(in.data(), 35) == 35);
    std::vector<float> tail(55, -1.0f);
    assert(rb.pop(tail.data(), 55) == 55);
    for (size_t i = 0; i < 20; ++i) assert(tail[i] == static_cast<float>(30 + i));
    for (size_t i = 0; i < 35; ++i) assert(tail[20 + i] == static_cast<float>(i));
    std::cout << "[PASS] SPSC ring buffer wraparound\n";
}

static void test_exact_delay_compensation() {
    constexpr uint32_t kRate = 48000;
    constexpr int kDelayMs = 10; // exact 480 frames at 48 kHz
    dsp::ChannelProcessor proc(kRate, 500);
    proc.set_delay_ms(kDelayMs);
    proc.set_volume(1.0f);
    proc.set_mute(false);
    proc.reset();

    constexpr size_t kFrames = 1024;
    std::vector<float> in(kFrames * 2, 0.0f);
    std::vector<float> out(kFrames * 2, 0.0f);
    in[0] = 0.5f;
    in[1] = -0.5f;

    proc.process_stereo(in.data(), out.data(), kFrames);
    int peak_idx = -1;
    for (size_t f = 0; f < kFrames; ++f) {
        if (std::fabs(out[f * 2]) > 0.25f) {
            peak_idx = static_cast<int>(f);
            break;
        }
    }
    assert(peak_idx == 480);
    assert(std::fabs(out[peak_idx * 2] - 0.5f) < 1e-4f);
    assert(std::fabs(out[peak_idx * 2 + 1] + 0.5f) < 1e-4f);
    std::cout << "[PASS] Exact sample delay (10 ms == 480 frames @ 48 kHz)\n";
}

static void test_soft_limiter_and_mute_ramp() {
    assert(dsp::soft_limit(0.5f) == 0.5f);
    const float loud = dsp::soft_limit(3.0f);
    assert(loud > 0.92f && loud <= 1.0f);

    dsp::ChannelProcessor proc(48000, 100);
    proc.set_volume(1.0f);
    proc.set_mute(false);
    proc.reset();
    proc.set_mute(true);

    std::vector<float> in(4096 * 2, 0.5f);
    std::vector<float> out(4096 * 2, 0.0f);
    proc.process_stereo(in.data(), out.data(), 4096);
    // Smooth fade: early sample still > 0, final sample silenced cleanly.
    assert(out[0] > 0.1f);
    assert(std::fabs(out[(4096 - 1) * 2]) < 1e-4f);
    std::cout << "[PASS] Soft-clip limiter & click-free mute ramp\n";
}

static void test_sync_ping_and_level_meter() {
    dsp::SyncPingGenerator ping(48000);
    ping.trigger();
    std::vector<float> buf(1024 * 2, 0.0f);
    ping.mix_into_stereo(buf.data(), 1024);
    const auto lvl = dsp::compute_stereo_level(buf.data(), 1024);
    assert(lvl.rms_l > 0.05f);
    assert(lvl.peak_l > 0.2f);
    assert(std::fabs(lvl.rms_l - lvl.rms_r) < 1e-5f);
    std::cout << "[PASS] Sync ping generator & stereo RMS/peak meter\n";
}

static void test_pw_dump_parser_and_auto_align() {
    const std::string sample = R"json([
      {"id":31,"type":"PipeWire:Interface:Metadata","props":{"metadata.name":"default"},
       "metadata":[{"key":"default.audio.sink","value":{"name":"alsa_output.pci-0.analog-stereo"}}]},
      {"id":40,"type":"PipeWire:Interface:Device","info":{"props":{"device.bus":"bluetooth","api.bluez5.codec":"aac"}}},
      {"id":50,"type":"PipeWire:Interface:Node","info":{"state":"running","props":{
        "media.class":"Audio/Sink","node.name":"bluez_output.AA_BB.1","node.description":"AirPods Pro","device.id":40,"object.serial":101}}},
      {"id":51,"type":"PipeWire:Interface:Node","info":{"state":"idle","props":{
        "media.class":"Audio/Sink","node.name":"alsa_output.pci-0.analog-stereo","node.description":"Built-in Speakers","object.serial":102}}}
    ])json";

    ParsedGraph graph;
    std::string err;
    assert(parse_pw_dump_json(sample, graph, err));
    assert(graph.default_sink_name == "alsa_output.pci-0.analog-stereo");
    assert(graph.sinks.size() == 2);
    assert(graph.sinks[0].kind == SinkKind::Bluetooth);
    assert(graph.sinks[0].codec == "aac");
    assert(graph.sinks[0].estimated_latency_ms() == 180);
    assert(graph.sinks[1].kind == SinkKind::Wired);
    assert(graph.sinks[1].is_default);

    auto delays = compute_auto_align_delays(graph.sinks);
    assert(delays["bluez_output.AA_BB.1"] == 0);
    assert(delays["alsa_output.pci-0.analog-stereo"] == 170);
    std::cout << "[PASS] pw-dump JSON parser & auto-align math\n";
}

int main() {
    test_spsc_ring_buffer();
    test_exact_delay_compensation();
    test_soft_limiter_and_mute_ramp();
    test_sync_ping_and_level_meter();
    test_pw_dump_parser_and_auto_align();
    std::cout << "\nAll C++20 DSP & backend tests passed!\n";
    return 0;
}
