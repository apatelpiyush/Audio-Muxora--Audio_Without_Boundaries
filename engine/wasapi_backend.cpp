#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <cfgmgr32.h>
#include <functiondiscoverykeys_devpkey.h>
#include <initguid.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <propsys.h>

#ifdef _MSC_VER
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "avrt.lib")
#pragma comment(lib, "cfgmgr32.lib")
#endif

#include "wasapi_backend.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>

#include "json.hpp"

namespace multiaudio {
namespace {

constexpr uint32_t kRingBufferFrames = 48000 / 2; // 500 ms headroom per output branch

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    T* get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    T** put() {
        reset();
        return &ptr_;
    }
    explicit operator bool() const { return ptr_ != nullptr; }

    void reset(T* p = nullptr) {
        if (ptr_) ptr_->Release();
        ptr_ = p;
    }

private:
    T* ptr_ = nullptr;
};

struct ComThreadInit {
    HRESULT hr = E_FAIL;
    explicit ComThreadInit(DWORD coinit = COINIT_MULTITHREADED) {
        hr = CoInitializeEx(nullptr, coinit);
    }
    ~ComThreadInit() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

struct WaveFormatGuard {
    WAVEFORMATEX* ptr = nullptr;
    ~WaveFormatGuard() {
        if (ptr) CoTaskMemFree(ptr);
    }
};

struct PropVariantGuard {
    PROPVARIANT pv;
    PropVariantGuard() { PropVariantInit(&pv); }
    ~PropVariantGuard() { PropVariantClear(&pv); }
};

struct EventGuard {
    HANDLE h = nullptr;
    explicit EventGuard(HANDLE handle = nullptr) : h(handle) {}
    ~EventGuard() {
        if (h) CloseHandle(h);
    }
    operator HANDLE() const { return h; }
};

std::string wide_to_utf8(const wchar_t* ws) {
    if (!ws || ws[0] == L'\0') return "";
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return "";
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (needed <= 1) return L"";
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), needed);
    return out;
}

std::string get_device_property_string(IMMDevice* dev, const PROPERTYKEY& key) {
    ComPtr<IPropertyStore> store;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, store.put()))) return "";
    PropVariantGuard prop;
    if (FAILED(store->GetValue(key, &prop.pv))) return "";
    if (prop.pv.vt == VT_LPWSTR && prop.pv.pwszVal) {
        return wide_to_utf8(prop.pv.pwszVal);
    }
    return "";
}

std::string get_device_id(IMMDevice* dev) {
    LPWSTR raw = nullptr;
    if (FAILED(dev->GetId(&raw)) || !raw) return "";
    std::string id = wide_to_utf8(raw);
    CoTaskMemFree(raw);
    return id;
}

struct PnpBusInfo {
    std::vector<std::string> parent_ids;
};

PnpBusInfo query_endpoint_pnp_parents(const std::string& mmdevice_id) {
    PnpBusInfo info;
    if (mmdevice_id.empty()) return info;

    std::wstring inst_id = L"SWD\\MMDEVAPI\\" + utf8_to_wide(mmdevice_id);
    DEVINST devinst = 0;
    if (CM_Locate_DevNodeW(&devinst, inst_id.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
        return info;
    }

    DEVINST cur = devinst;
    for (int depth = 0; depth < 3; ++depth) {
        DEVINST parent = 0;
        if (CM_Get_Parent(&parent, cur, 0) != CR_SUCCESS) break;

        ULONG len = 0;
        if (CM_Get_Device_ID_Size(&len, parent, 0) != CR_SUCCESS || len == 0) break;
        std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
        if (CM_Get_Device_IDW(parent, buf.data(), len + 1, 0) != CR_SUCCESS) break;

        std::string id_str = to_lower(wide_to_utf8(buf.c_str()));
        if (id_str.empty() || id_str.rfind("htree\\root", 0) == 0) break;
        info.parent_ids.push_back(std::move(id_str));
        cur = parent;
    }
    return info;
}

SinkKind classify_wasapi_kind(
    const std::string& friendly_name,
    const std::string& iface_desc,
    const PnpBusInfo& pnp,
    std::string& out_codec
) {
    out_codec.clear();
    const std::string combined = to_lower(friendly_name + " " + iface_desc);

    // 1. Prefer real Windows PnP parent enumerator / bus IDs over fragile name guesses.
    for (const auto& pid : pnp.parent_ids) {
        if (pid.rfind("bthenum\\", 0) == 0 ||
            pid.rfind("bthhfenum\\", 0) == 0 ||
            pid.rfind("bthle", 0) == 0 ||
            pid.rfind("bth\\", 0) == 0) {
            if (pid.find("0000110b") != std::string::npos) {
                out_codec = "a2dp";
            } else if (pid.rfind("bthhfenum\\", 0) == 0 || pid.find("0000111e") != std::string::npos) {
                out_codec = "hfp";
            } else if (pid.rfind("bthle", 0) == 0) {
                out_codec = "le";
            }
            return SinkKind::Bluetooth;
        }
    }

    if (combined.find("vb-audio") != std::string::npos ||
        combined.find("cable input") != std::string::npos ||
        combined.find("voicemeeter") != std::string::npos ||
        combined.find("steam streaming") != std::string::npos ||
        combined.find("virtual") != std::string::npos) {
        return SinkKind::Virtual;
    }

    if (!pnp.parent_ids.empty()) {
        const auto& immediate = pnp.parent_ids.front();
        if (immediate.rfind("root\\", 0) == 0) {
            return SinkKind::Virtual;
        }
        if (immediate.rfind("usb\\", 0) == 0) {
            return SinkKind::Usb;
        }
        if (immediate.rfind("display\\", 0) == 0) {
            return SinkKind::Hdmi;
        }
    }

    // 2. Name/interface fallback (HDMI/DP over HDAUDIO, USB, BT if PnP lookup failed).
    if (combined.find("bluetooth") != std::string::npos ||
        combined.find("airpods") != std::string::npos ||
        combined.find("earbuds") != std::string::npos ||
        combined.find("buds") != std::string::npos ||
        combined.find("headset") != std::string::npos ||
        combined.find("bth") != std::string::npos ||
        combined.find("hands-free") != std::string::npos ||
        combined.find("a2dp") != std::string::npos) {
        return SinkKind::Bluetooth;
    }
    if (combined.find("hdmi") != std::string::npos ||
        combined.find("displayport") != std::string::npos ||
        combined.find("nvidia high definition") != std::string::npos ||
        combined.find("amd high definition") != std::string::npos) {
        return SinkKind::Hdmi;
    }
    if (combined.find("usb") != std::string::npos) {
        return SinkKind::Usb;
    }
    return SinkKind::Wired;
}

bool parse_wave_format(
    const WAVEFORMATEX* wf,
    dsp::SampleFormat& out_fmt,
    uint32_t& out_channels,
    uint32_t& out_rate
) {
    if (!wf || wf->nChannels == 0 || wf->nSamplesPerSec == 0) return false;
    out_channels = wf->nChannels;
    out_rate = wf->nSamplesPerSec;

    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && wf->wBitsPerSample == 32) {
        out_fmt = dsp::SampleFormat::Float32;
        return true;
    }
    if (wf->wFormatTag == WAVE_FORMAT_PCM) {
        if (wf->wBitsPerSample == 16) { out_fmt = dsp::SampleFormat::Int16; return true; }
        if (wf->wBitsPerSample == 24) { out_fmt = dsp::SampleFormat::Int24; return true; }
        if (wf->wBitsPerSample == 32) { out_fmt = dsp::SampleFormat::Int32; return true; }
        return false;
    }
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) && wf->wBitsPerSample == 32) {
            out_fmt = dsp::SampleFormat::Float32;
            return true;
        }
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            if (wf->wBitsPerSample == 16) { out_fmt = dsp::SampleFormat::Int16; return true; }
            if (wf->wBitsPerSample == 24) { out_fmt = dsp::SampleFormat::Int24; return true; }
            if (wf->wBitsPerSample == 32) { out_fmt = dsp::SampleFormat::Int32; return true; }
        }
    }
    return false;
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

WasapiEngine::WasapiEngine() = default;

WasapiEngine::~WasapiEngine() {
    stop();
}

bool WasapiEngine::refresh_devices() {
    ComThreadInit com;
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(enumerator.put())
    );
    if (FAILED(hr)) {
        std::lock_guard<std::mutex> lk(mu_);
        wasapi_available_ = false;
        status_message_ = "Failed to initialize WASAPI MMDeviceEnumerator";
        return false;
    }

    std::string default_id;
    {
        ComPtr<IMMDevice> def_dev;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, def_dev.put()))) {
            default_id = get_device_id(def_dev.get());
        }
    }

    ComPtr<IMMDeviceCollection> collection;
    hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.put());
    if (FAILED(hr)) {
        std::lock_guard<std::mutex> lk(mu_);
        wasapi_available_ = false;
        status_message_ = "Failed to enumerate active Windows audio endpoints";
        return false;
    }

    UINT count = 0;
    collection->GetCount(&count);

    std::vector<AudioSink> discovered;
    discovered.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(collection->Item(i, dev.put()))) continue;
        std::string id = get_device_id(dev.get());
        if (id.empty()) continue;

        std::string friendly = get_device_property_string(dev.get(), PKEY_Device_FriendlyName);
        std::string iface = get_device_property_string(dev.get(), PKEY_DeviceInterface_FriendlyName);
        if (friendly.empty()) friendly = iface.empty() ? id : iface;

        const PnpBusInfo pnp = query_endpoint_pnp_parents(id);
        std::string bt_codec;

        AudioSink sink;
        sink.node_id = static_cast<int>(i);
        sink.serial = static_cast<int>(i);
        sink.name = id;
        sink.description = friendly;
        sink.kind = classify_wasapi_kind(friendly, iface, pnp, bt_codec);
        sink.codec = std::move(bt_codec);
        sink.is_virtual = (sink.kind == SinkKind::Virtual);
        sink.is_default = (id == default_id);
        sink.channels = 2;
        sink.active_state = "idle";
        discovered.push_back(std::move(sink));
    }

    std::sort(discovered.begin(), discovered.end(), [](const AudioSink& a, const AudioSink& b) {
        const int ra = sink_sort_rank(a.kind);
        const int rb = sink_sort_rank(b.kind);
        if (ra != rb) return ra < rb;
        return to_lower(a.description) < to_lower(b.description);
    });

    std::lock_guard<std::mutex> lk(mu_);
    wasapi_available_ = true;
    default_sink_id_ = default_id;
    sinks_ = std::move(discovered);
    for (const auto& s : sinks_) {
        if (device_configs_.find(s.name) == device_configs_.end()) {
            device_configs_[s.name] = DeviceConfig{};
        }
    }
    if (!active_.load()) {
        status_message_ = "Ready (WASAPI)";
    }
    return true;
}

bool WasapiEngine::start(std::string& err) {
    refresh_devices();
    std::lock_guard<std::mutex> lk(mu_);
    if (!wasapi_available_) {
        err = status_message_;
        return false;
    }
    if (active_.load()) return true;

    // Prefer a virtual cable endpoint (e.g. VB-Cable) as the loopback source so
    // physical speakers don't double-play or self-feedback.
    std::string chosen_capture_id;
    bool using_virtual = false;
    for (const auto& s : sinks_) {
        if (s.is_virtual) {
            chosen_capture_id = s.name;
            using_virtual = true;
            break;
        }
    }
    if (chosen_capture_id.empty()) {
        chosen_capture_id = default_sink_id_;
    }
    if (chosen_capture_id.empty() && !sinks_.empty()) {
        chosen_capture_id = sinks_.front().name;
    }
    if (chosen_capture_id.empty()) {
        err = "No active Windows audio output device found for loopback capture.";
        return false;
    }

    active_capture_id_ = chosen_capture_id;
    frames_processed_.store(0);
    underruns_.store(0);
    total_dropped_blocks_.store(0);
    stop_requested_.store(false);
    active_.store(true);

    bool skipped_self = false;
    for (const auto& s : sinks_) {
        if (s.is_virtual) continue;
        const auto& cfg = device_configs_[s.name];
        if (!cfg.enabled) continue;
        if (!using_virtual && s.name == active_capture_id_) {
            skipped_self = true;
            continue;
        }
        spawn_branch_locked(s, cfg);
    }

    capture_thread_ = std::thread(&WasapiEngine::capture_thread_loop, this, chosen_capture_id);

    if (skipped_self) {
        status_message_ = "Streaming (default output skipped to avoid feedback — install VB-Cable to route to all speakers including default)";
    } else if (using_virtual) {
        status_message_ = "WASAPI C++ DSP engine streaming (virtual cable mode)";
    } else {
        status_message_ = "WASAPI C++ DSP engine streaming (loopback mode)";
    }
    return true;
}

void WasapiEngine::stop() {
    if (!active_.load() && !capture_thread_.joinable()) return;
    stop_requested_.store(true);
    active_.store(false);

    if (capture_thread_.joinable()) {
        capture_thread_.join();
    }
    stop_all_branches();

    std::lock_guard<std::mutex> lk(mu_);
    active_capture_id_.clear();
    status_message_ = "Stopped (WASAPI)";
    rms_l_.store(0.0f);
    rms_r_.store(0.0f);
    peak_l_.store(0.0f);
    peak_r_.store(0.0f);
}

void WasapiEngine::spawn_branch_locked(const AudioSink& sink, const DeviceConfig& cfg) {
    if (branches_.find(sink.name) != branches_.end()) return;

    auto branch = std::make_shared<OutputBranch>();
    branch->endpoint_id = sink.name;
    branch->description = sink.description;
    branch->ring = std::make_unique<dsp::SpscRingBuffer<float>>(kRingBufferFrames * kDefaultChannels);
    branch->dsp = std::make_unique<dsp::ChannelProcessor>(kDefaultSampleRate, kMaxDelayMs);
    branch->dsp->set_delay_ms(cfg.delay_ms);
    branch->dsp->set_volume(cfg.volume);
    branch->dsp->set_mute(cfg.muted);
    branch->dsp->reset();

    branch->render_thread = std::thread(&WasapiEngine::render_thread_loop, this, branch);
    branches_[sink.name] = std::move(branch);
}

void WasapiEngine::stop_branch(const std::shared_ptr<OutputBranch>& branch) {
    if (!branch) return;
    branch->stop_flag.store(true, std::memory_order_release);
    if (branch->render_thread.joinable()) {
        branch->render_thread.join();
    }
}

void WasapiEngine::stop_all_branches() {
    std::vector<std::shared_ptr<OutputBranch>> list;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& kv : branches_) list.push_back(kv.second);
        branches_.clear();
    }
    for (const auto& br : list) stop_branch(br);
}

void WasapiEngine::capture_thread_loop(std::string capture_endpoint_id) {
    ComThreadInit com;
    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr)) {
        std::cerr << "[WASAPI capture] CoCreateInstance(MMDeviceEnumerator) failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    ComPtr<IMMDevice> dev;
    std::wstring wid = utf8_to_wide(capture_endpoint_id);
    hr = enumerator->GetDevice(wid.c_str(), dev.put());
    if (FAILED(hr)) {
        std::cerr << "[WASAPI capture] GetDevice failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    ComPtr<IAudioClient> client;
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put()));
    if (FAILED(hr)) {
        std::cerr << "[WASAPI capture] Activate(IAudioClient) failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    WaveFormatGuard mix_fmt;
    hr = client->GetMixFormat(&mix_fmt.ptr);
    if (FAILED(hr) || !mix_fmt.ptr) {
        std::cerr << "[WASAPI capture] GetMixFormat failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    dsp::SampleFormat src_fmt = dsp::SampleFormat::Float32;
    uint32_t src_ch = 2;
    uint32_t src_rate = kDefaultSampleRate;
    if (!parse_wave_format(mix_fmt.ptr, src_fmt, src_ch, src_rate)) {
        std::cerr << "[WASAPI capture] Unsupported mix format: tag=" << mix_fmt.ptr->wFormatTag
                  << " ch=" << mix_fmt.ptr->nChannels
                  << " rate=" << mix_fmt.ptr->nSamplesPerSec
                  << " bits=" << mix_fmt.ptr->wBitsPerSample << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    int latency_ms = 20;
    size_t ping_block_frames = kDefaultBlockFrames;
    {
        std::lock_guard<std::mutex> lk(mu_);
        const auto& preset = get_preset(preset_key_);
        latency_ms = preset.stream_latency_ms;
        ping_block_frames = preset.block_frames;
    }
    const REFERENCE_TIME buffer_duration = static_cast<REFERENCE_TIME>(std::max(10, latency_ms)) * 10000;
    hr = client->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        buffer_duration,
        0,
        mix_fmt.ptr,
        nullptr);
    if (FAILED(hr)) {
        std::cerr << "[WASAPI capture] Initialize(loopback) failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    ComPtr<IAudioCaptureClient> cap_client;
    hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(cap_client.put()));
    if (FAILED(hr)) {
        std::cerr << "[WASAPI capture] GetService(IAudioCaptureClient) failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    hr = client->Start();
    if (FAILED(hr)) {
        std::cerr << "[WASAPI capture] Start failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }
    std::cerr << "[WASAPI capture] Started (" << src_rate << " Hz, " << src_ch << " ch, "
              << mix_fmt.ptr->wBitsPerSample << "-bit, buf=" << latency_ms << " ms)" << std::endl;

    dsp::StereoResampler resampler(src_rate, kDefaultSampleRate);
    std::vector<float> stereo_raw;
    std::vector<float> stereo_48k;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        UINT32 packet_frames = 0;
        if (FAILED(cap_client->GetNextPacketSize(&packet_frames))) break;

        if (packet_frames == 0) {
            if (ping_gen_.is_playing()) {
                const size_t ping_frames = ping_block_frames;
                stereo_48k.assign(ping_frames * 2, 0.0f);
                ping_gen_.mix_into_stereo(stereo_48k.data(), ping_frames);

                const auto lvl = dsp::compute_stereo_level(stereo_48k.data(), ping_frames);
                rms_l_.store(lvl.rms_l, std::memory_order_relaxed);
                rms_r_.store(lvl.rms_r, std::memory_order_relaxed);
                peak_l_.store(lvl.peak_l, std::memory_order_relaxed);
                peak_r_.store(lvl.peak_r, std::memory_order_relaxed);

                std::vector<std::shared_ptr<OutputBranch>> active_branches;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    for (const auto& kv : branches_) active_branches.push_back(kv.second);
                }
                for (const auto& br : active_branches) {
                    const size_t need = ping_frames * 2;
                    if (br->ring->push(stereo_48k.data(), need) < need) {
                        br->dropped_blocks.fetch_add(1, std::memory_order_relaxed);
                        total_dropped_blocks_.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                frames_processed_.fetch_add(ping_frames, std::memory_order_relaxed);
            } else {
                rms_l_.store(rms_l_.load() * 0.85f, std::memory_order_relaxed);
                rms_r_.store(rms_r_.load() * 0.85f, std::memory_order_relaxed);
                peak_l_.store(peak_l_.load() * 0.85f, std::memory_order_relaxed);
                peak_r_.store(peak_r_.load() * 0.85f, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            continue;
        }

        while (packet_frames > 0 && !stop_requested_.load(std::memory_order_acquire)) {
            BYTE* data = nullptr;
            UINT32 num_frames = 0;
            DWORD flags = 0;
            HRESULT hr = cap_client->GetBuffer(&data, &num_frames, &flags, nullptr, nullptr);
            if (FAILED(hr)) break;

            if (num_frames > 0) {
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT || !data) {
                    stereo_raw.assign(static_cast<size_t>(num_frames) * 2, 0.0f);
                } else {
                    dsp::convert_to_stereo_f32(data, src_fmt, src_ch, num_frames, stereo_raw);
                }
                resampler.process(stereo_raw.data(), num_frames, stereo_48k);
                const size_t out_frames = stereo_48k.size() / 2;

                ping_gen_.mix_into_stereo(stereo_48k.data(), out_frames);

                const auto lvl = dsp::compute_stereo_level(stereo_48k.data(), out_frames);
                rms_l_.store(lvl.rms_l, std::memory_order_relaxed);
                rms_r_.store(lvl.rms_r, std::memory_order_relaxed);
                peak_l_.store(lvl.peak_l, std::memory_order_relaxed);
                peak_r_.store(lvl.peak_r, std::memory_order_relaxed);

                std::vector<std::shared_ptr<OutputBranch>> active_branches;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    active_branches.reserve(branches_.size());
                    for (const auto& kv : branches_) active_branches.push_back(kv.second);
                }
                for (const auto& br : active_branches) {
                    const size_t need = out_frames * 2;
                    if (br->ring->push(stereo_48k.data(), need) < need) {
                        br->dropped_blocks.fetch_add(1, std::memory_order_relaxed);
                        total_dropped_blocks_.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                frames_processed_.fetch_add(out_frames, std::memory_order_relaxed);
            }

            cap_client->ReleaseBuffer(num_frames);
            if (FAILED(cap_client->GetNextPacketSize(&packet_frames))) break;
        }
    }

    client->Stop();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

void WasapiEngine::render_thread_loop(std::shared_ptr<OutputBranch> branch) {
    ComThreadInit com;
    DWORD task_idx = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_idx);

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.put()));
    if (FAILED(hr)) {
        std::cerr << "[WASAPI render " << branch->description << "] CoCreateInstance failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    ComPtr<IMMDevice> dev;
    std::wstring wid = utf8_to_wide(branch->endpoint_id);
    hr = enumerator->GetDevice(wid.c_str(), dev.put());
    if (FAILED(hr)) {
        std::cerr << "[WASAPI render " << branch->description << "] GetDevice failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    ComPtr<IAudioClient> client;
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put()));
    if (FAILED(hr)) {
        std::cerr << "[WASAPI render " << branch->description << "] Activate(IAudioClient) failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    WaveFormatGuard mix_fmt;
    hr = client->GetMixFormat(&mix_fmt.ptr);
    if (FAILED(hr) || !mix_fmt.ptr) {
        std::cerr << "[WASAPI render " << branch->description << "] GetMixFormat failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    dsp::SampleFormat dst_fmt = dsp::SampleFormat::Float32;
    uint32_t dst_ch = 2;
    uint32_t dst_rate = kDefaultSampleRate;
    if (!parse_wave_format(mix_fmt.ptr, dst_fmt, dst_ch, dst_rate)) {
        std::cerr << "[WASAPI render " << branch->description << "] Unsupported mix format: tag="
                  << mix_fmt.ptr->wFormatTag << " ch=" << mix_fmt.ptr->nChannels
                  << " rate=" << mix_fmt.ptr->nSamplesPerSec
                  << " bits=" << mix_fmt.ptr->wBitsPerSample << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    EventGuard event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    int latency_ms = 20;
    {
        std::lock_guard<std::mutex> lk(mu_);
        latency_ms = get_preset(preset_key_).stream_latency_ms;
    }
    const REFERENCE_TIME buffer_duration = static_cast<REFERENCE_TIME>(std::max(10, latency_ms)) * 10000;
    hr = client->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        buffer_duration,
        0,
        mix_fmt.ptr,
        nullptr);
    if (FAILED(hr)) {
        std::cerr << "[WASAPI render " << branch->description << "] Initialize failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }
    hr = client->SetEventHandle(event);
    if (FAILED(hr)) {
        std::cerr << "[WASAPI render " << branch->description << "] SetEventHandle failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    ComPtr<IAudioRenderClient> render_client;
    hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(render_client.put()));
    if (FAILED(hr)) {
        std::cerr << "[WASAPI render " << branch->description << "] GetService(IAudioRenderClient) failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    UINT32 buffer_frames = 0;
    hr = client->GetBufferSize(&buffer_frames);
    if (FAILED(hr) || buffer_frames == 0) {
        std::cerr << "[WASAPI render " << branch->description << "] GetBufferSize failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }

    hr = client->Start();
    if (FAILED(hr)) {
        std::cerr << "[WASAPI render " << branch->description << "] Start failed: 0x"
                  << std::hex << static_cast<unsigned long>(hr) << std::dec << std::endl;
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        return;
    }
    std::cerr << "[WASAPI render " << branch->description << "] Started (" << dst_rate << " Hz, "
              << dst_ch << " ch, " << mix_fmt.ptr->wBitsPerSample << "-bit, buf=" << buffer_frames
              << " frames)" << std::endl;

    dsp::StereoResampler resampler(kDefaultSampleRate, dst_rate);
    std::vector<float> in_48k;
    std::vector<float> dsp_48k;
    std::vector<float> out_dst_rate;

    while (!stop_requested_.load(std::memory_order_acquire) && !branch->stop_flag.load(std::memory_order_acquire)) {
        DWORD wait_rc = WaitForSingleObject(event, 40);
        if (wait_rc != WAIT_OBJECT_0 && wait_rc != WAIT_TIMEOUT) break;

        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding))) break;
        if (padding >= buffer_frames) continue;

        const UINT32 avail_dst_frames = buffer_frames - padding;
        const size_t need_48k_frames = resampler.is_passthrough()
            ? static_cast<size_t>(avail_dst_frames)
            : static_cast<size_t>(std::ceil(static_cast<double>(avail_dst_frames) * kDefaultSampleRate / dst_rate));

        in_48k.assign(need_48k_frames * 2, 0.0f);
        dsp_48k.resize(need_48k_frames * 2);

        const size_t popped = branch->ring->pop(in_48k.data(), need_48k_frames * 2);
        if (popped < need_48k_frames * 2) {
            branch->underruns.fetch_add(1, std::memory_order_relaxed);
            underruns_.fetch_add(1, std::memory_order_relaxed);
        }

        // Run through this device's dedicated C++20 delay line + smoothed volume/mute + soft limiter.
        branch->dsp->process_stereo(in_48k.data(), dsp_48k.data(), need_48k_frames);

        const float* final_stereo = dsp_48k.data();
        if (!resampler.is_passthrough()) {
            resampler.process(dsp_48k.data(), need_48k_frames, out_dst_rate);
            if (out_dst_rate.size() < static_cast<size_t>(avail_dst_frames) * 2) {
                out_dst_rate.resize(static_cast<size_t>(avail_dst_frames) * 2, 0.0f);
            }
            final_stereo = out_dst_rate.data();
        }

        BYTE* out_ptr = nullptr;
        if (SUCCEEDED(render_client->GetBuffer(avail_dst_frames, &out_ptr)) && out_ptr) {
            dsp::convert_from_stereo_f32(final_stereo, avail_dst_frames, dst_fmt, dst_ch, out_ptr);
            render_client->ReleaseBuffer(avail_dst_frames, 0);
        }
    }

    client->Stop();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

bool WasapiEngine::set_device_enabled(const std::string& sink_name, bool enabled, std::string& err) {
    std::shared_ptr<OutputBranch> to_stop;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& cfg = device_configs_[sink_name];
        cfg.enabled = enabled;
        if (!active_.load()) return true;

        if (!enabled) {
            auto it = branches_.find(sink_name);
            if (it != branches_.end()) {
                to_stop = it->second;
                branches_.erase(it);
            }
        } else {
            bool capture_is_virtual = false;
            for (const auto& s : sinks_) {
                if (s.name == active_capture_id_ && s.is_virtual) {
                    capture_is_virtual = true;
                    break;
                }
            }
            if (!capture_is_virtual && sink_name == active_capture_id_) {
                err = "Cannot enable the active loopback endpoint itself (prevents feedback). Install VB-Cable as virtual source to route to all outputs.";
                cfg.enabled = false;
                return false;
            }
            bool found = false;
            for (const auto& s : sinks_) {
                if (s.name == sink_name) {
                    spawn_branch_locked(s, cfg);
                    found = true;
                    break;
                }
            }
            if (!found) {
                err = "Device not currently active: " + sink_name;
                return false;
            }
        }
    }
    if (to_stop) stop_branch(to_stop);
    return true;
}

void WasapiEngine::set_device_delay(const std::string& sink_name, int delay_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    const int clamped = std::clamp(delay_ms, 0, static_cast<int>(kMaxDelayMs));
    device_configs_[sink_name].delay_ms = clamped;
    auto it = branches_.find(sink_name);
    if (it != branches_.end() && it->second->dsp) {
        it->second->dsp->set_delay_ms(clamped);
    }
}

void WasapiEngine::set_device_volume(const std::string& sink_name, float volume) {
    std::lock_guard<std::mutex> lk(mu_);
    const float clamped = std::clamp(volume, 0.0f, 1.5f);
    device_configs_[sink_name].volume = clamped;
    auto it = branches_.find(sink_name);
    if (it != branches_.end() && it->second->dsp) {
        it->second->dsp->set_volume(clamped);
    }
}

void WasapiEngine::set_device_mute(const std::string& sink_name, bool muted) {
    std::lock_guard<std::mutex> lk(mu_);
    device_configs_[sink_name].muted = muted;
    auto it = branches_.find(sink_name);
    if (it != branches_.end() && it->second->dsp) {
        it->second->dsp->set_mute(muted);
    }
}

void WasapiEngine::set_preset(const std::string& preset_key) {
    std::lock_guard<std::mutex> lk(mu_);
    preset_key_ = get_preset(preset_key).key;
}

void WasapiEngine::select_all() {
    std::lock_guard<std::mutex> lk(mu_);
    bool capture_is_virtual = false;
    for (const auto& s : sinks_) {
        if (s.name == active_capture_id_ && s.is_virtual) {
            capture_is_virtual = true;
            break;
        }
    }
    for (const auto& s : sinks_) {
        if (s.is_virtual) continue;
        if (active_.load() && !capture_is_virtual && s.name == active_capture_id_) continue;
        auto& cfg = device_configs_[s.name];
        cfg.enabled = true;
        if (active_.load() && branches_.find(s.name) == branches_.end()) {
            spawn_branch_locked(s, cfg);
        }
    }
}

std::map<std::string, int> WasapiEngine::auto_align_enabled() {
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

void WasapiEngine::trigger_sync_ping() {
    ping_gen_.trigger();
}

DspTelemetry WasapiEngine::telemetry() const {
    DspTelemetry t;
    t.frames_processed = frames_processed_.load(std::memory_order_relaxed);
    t.underruns = underruns_.load(std::memory_order_relaxed);
    t.dropped_blocks = total_dropped_blocks_.load(std::memory_order_relaxed);
    t.master_rms_l = rms_l_.load(std::memory_order_relaxed);
    t.master_rms_r = rms_r_.load(std::memory_order_relaxed);
    t.master_peak_l = peak_l_.load(std::memory_order_relaxed);
    t.master_peak_r = peak_r_.load(std::memory_order_relaxed);
    t.sample_rate = kDefaultSampleRate;
    std::lock_guard<std::mutex> lk(mu_);
    t.block_frames = get_preset(preset_key_).block_frames;
    return t;
}

std::string WasapiEngine::state_json() {
    std::lock_guard<std::mutex> lk(mu_);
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
    std::ostringstream oss;
    oss << "{";
    oss << "\"available\":" << (wasapi_available_ ? "true" : "false") << ",";
    oss << "\"active\":" << (active_.load() ? "true" : "false") << ",";
    oss << "\"message\":" << json_quote(status_message_) << ",";
    oss << "\"preset\":" << json_quote(preset_key_) << ",";
    oss << "\"default_sink\":" << json_quote(default_sink_id_) << ",";
    oss << "\"engine\":\"C++20 Real-Time DSP (Windows WASAPI)\",";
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
    bool first = true;
    for (const auto& s : sinks_) {
        if (s.is_virtual) continue;
        if (!first) oss << ",";
        first = false;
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

#endif // _WIN32
