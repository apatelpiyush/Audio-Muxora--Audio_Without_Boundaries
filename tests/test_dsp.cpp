#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "audio_convert.hpp"
#include "audio_dsp.hpp"
#include "json.hpp"
#include "models.hpp"
#ifndef _WIN32
#include "pipewire_backend.hpp"
#endif

// Always execute test assertions even when compiled with -DNDEBUG (Release builds).
#define CHECK(expr)                                                                        \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #expr << "\n";  \
            std::exit(1);                                                                  \
        }                                                                                  \
    } while (0)

using namespace multiaudio;

static void test_spsc_ring_buffer() {
    dsp::SpscRingBuffer<float> rb(16); // rounds up to 64
    std::vector<float> in(50);
    for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<float>(i);

    CHECK(rb.push(in.data(), in.size()) == 50);
    CHECK(rb.available_read() == 50);

    std::vector<float> out(50, -1.0f);
    CHECK(rb.pop(out.data(), 30) == 30);
    for (size_t i = 0; i < 30; ++i) CHECK(out[i] == static_cast<float>(i));

    // Push more to force wraparound past capacity boundary.
    CHECK(rb.push(in.data(), 35) == 35);
    std::vector<float> tail(55, -1.0f);
    CHECK(rb.pop(tail.data(), 55) == 55);
    for (size_t i = 0; i < 20; ++i) CHECK(tail[i] == static_cast<float>(30 + i));
    for (size_t i = 0; i < 35; ++i) CHECK(tail[20 + i] == static_cast<float>(i));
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
    CHECK(peak_idx == 480);
    CHECK(std::fabs(out[peak_idx * 2] - 0.5f) < 1e-4f);
    CHECK(std::fabs(out[peak_idx * 2 + 1] + 0.5f) < 1e-4f);
    std::cout << "[PASS] Exact sample delay (10 ms == 480 frames @ 48 kHz)\n";
}

static void test_soft_limiter_and_mute_ramp() {
    CHECK(dsp::soft_limit(0.5f) == 0.5f);
    const float loud = dsp::soft_limit(3.0f);
    CHECK(loud > 0.92f && loud <= 1.0f);

    dsp::ChannelProcessor proc(48000, 100);
    proc.set_volume(1.0f);
    proc.set_mute(false);
    proc.reset();
    proc.set_mute(true);

    std::vector<float> in(4096 * 2, 0.5f);
    std::vector<float> out(4096 * 2, 0.0f);
    proc.process_stereo(in.data(), out.data(), 4096);
    CHECK(out[0] > 0.1f);
    CHECK(std::fabs(out[(4096 - 1) * 2]) < 1e-4f);
    std::cout << "[PASS] Soft-clip limiter & click-free mute ramp\n";
}

static void test_sync_ping_and_level_meter() {
    dsp::SyncPingGenerator ping(48000);
    ping.trigger();
    std::vector<float> buf(1024 * 2, 0.0f);
    ping.mix_into_stereo(buf.data(), 1024);
    const auto lvl = dsp::compute_stereo_level(buf.data(), 1024);
    CHECK(lvl.rms_l > 0.05f);
    CHECK(lvl.peak_l > 0.2f);
    CHECK(std::fabs(lvl.rms_l - lvl.rms_r) < 1e-5f);
    std::cout << "[PASS] Sync ping generator & stereo RMS/peak meter\n";
}

static void test_pcm_convert_and_resampler() {
    // Roundtrip Int16 stereo
    const int16_t pcm16_in[4] = {16384, -16384, 32767, -32768};
    std::vector<float> stereo;
    dsp::convert_to_stereo_f32(pcm16_in, dsp::SampleFormat::Int16, 2, 2, stereo);
    CHECK(stereo.size() == 4);
    CHECK(std::fabs(stereo[0] - 0.5f) < 1e-3f);
    CHECK(std::fabs(stereo[1] + 0.5f) < 1e-3f);
    CHECK(std::fabs(stereo[2] - 1.0f) < 1e-3f);
    CHECK(std::fabs(stereo[3] + 1.0f) < 1e-3f);

    int16_t pcm16_out[4] = {};
    dsp::convert_from_stereo_f32(stereo.data(), 2, dsp::SampleFormat::Int16, 2, pcm16_out);
    CHECK(std::abs(pcm16_out[0] - 16384) <= 2);
    CHECK(std::abs(pcm16_out[1] + 16384) <= 2);

    // Mono -> Stereo duplication
    const float mono[2] = {0.25f, -0.75f};
    dsp::convert_to_stereo_f32(mono, dsp::SampleFormat::Float32, 1, 2, stereo);
    CHECK(stereo[0] == 0.25f && stereo[1] == 0.25f);
    CHECK(stereo[2] == -0.75f && stereo[3] == -0.75f);

    // 44.1 kHz -> 48 kHz resampler frame ratio check
    dsp::StereoResampler rs(44100, 48000);
    std::vector<float> in44(4410 * 2, 0.0f);
    for (size_t f = 0; f < 4410; ++f) {
        const float s = std::sin(2.0f * dsp::kPi * 440.0f * static_cast<float>(f) / 44100.0f);
        in44[f * 2] = s;
        in44[f * 2 + 1] = -s;
    }
    std::vector<float> out48;
    rs.process(in44.data(), 4410, out48);
    const size_t out_frames = out48.size() / 2;
    CHECK(out_frames >= 4795 && out_frames <= 4805);
    CHECK(std::fabs(out48[100] + out48[101]) < 1e-4f);
    std::cout << "[PASS] PCM16/mono conversion & 44.1->48 kHz streaming resampler\n";
}

static void test_auto_align_math() {
    AudioSink bt;
    bt.name = "bt";
    bt.kind = SinkKind::Bluetooth;
    bt.codec = "aac";
    AudioSink wired;
    wired.name = "wired";
    wired.kind = SinkKind::Wired;
    auto delays = compute_auto_align_delays({bt, wired});
    CHECK(delays["bt"] == 0);
    CHECK(delays["wired"] == 170);
    std::cout << "[PASS] Auto-align latency compensation math\n";
}

#ifndef _WIN32
static void test_pw_dump_parser() {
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
    CHECK(parse_pw_dump_json(sample, graph, err));
    CHECK(graph.default_sink_name == "alsa_output.pci-0.analog-stereo");
    CHECK(graph.sinks.size() == 2);
    CHECK(graph.sinks[0].kind == SinkKind::Bluetooth);
    CHECK(graph.sinks[0].codec == "aac");
    CHECK(graph.sinks[0].estimated_latency_ms() == 180);
    CHECK(graph.sinks[1].kind == SinkKind::Wired);
    CHECK(graph.sinks[1].is_default);
    std::cout << "[PASS] pw-dump JSON parser\n";
}
#endif

int main() {
    test_spsc_ring_buffer();
    test_exact_delay_compensation();
    test_soft_limiter_and_mute_ramp();
    test_sync_ping_and_level_meter();
    test_pcm_convert_and_resampler();
    test_auto_align_math();
#ifndef _WIN32
    test_pw_dump_parser();
#endif
    std::cout << "\nAll C++20 DSP & backend tests passed!\n";
    return 0;
}
