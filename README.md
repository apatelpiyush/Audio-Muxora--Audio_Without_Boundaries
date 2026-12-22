# Audio-Muxora (MultiAudio v1) — C++20 Real-Time DSP Engine + HTML/CSS Web UI

Split-architecture multi-device audio router:
- **Core Audio Engine (`engine/`)**: Pure **C++20** with zero external dependencies (`g++ -std=c++20 -O3 -pthread`).
  - Lock-free **SPSC ring buffer**
  - Independent per-device **stereo delay lines** (0–1000 ms) with **click-free 10 ms crossfade** when adjusting delay live (zero stream restarts!)
  - **Smoothed volume (0–150%) & mute ramps** (~8 ms) — zero zipper noise
  - **Soft-clip limiter** (`tanh` above 0.92) to protect speakers/ears
  - **Direct sync-ping click generator** mixed straight into the master DSP bus
  - **Real-time RMS + peak stereo metering**
  - **Non-blocking pipes** so a stalled Bluetooth headset never freezes wired speakers
- **Web UI (`web/`)**: Pure **HTML5 / CSS3 / Vanilla JS** dark studio console served straight from the C++ binary over `http://127.0.0.1:8787` (no npm, no build step).

## Build & Test

```bash
cd "/home/piyush-a-patel/Windows/Piyush/Projects/[C,C++]/Audio-Muxora"

# Compile engine + run C++20 DSP tests
make && make test

# Run the engine and open the Web UI in your browser
./build_and_run.sh --open
```

Or run manually on a custom port:
```bash
./build/multiaudio_engine --host 127.0.0.1 --port 8787
```

## Architecture & Portability

```text
  System Audio ──► Virtual Sink (multiaudio_virtual_bus)
                        │
                        ▼  (pw-record f32 stereo PCM)
              ┌─────────────────────────────┐
              │   C++20 Real-Time Engine    │
              │  • Sync Ping Mixer          │
              │  • RMS/Peak Meter           │
              │  • Per-Device DelayLine     │
              │  • Gain Ramp + Limiter      │
              │  • HTTP/JSON API (:8787)    │◄──► HTML/CSS/JS Studio UI
              └──────────────┬──────────────┘
               ┌─────────────┴─────────────┐
               ▼                           ▼
      BT Headphones (AAC)           Wired Speakers (+170 ms)
```

Because the DSP core (`engine/audio_dsp.hpp`), models (`engine/models.hpp`), HTTP API (`engine/http_server.cpp`), and UI (`web/`) are **completely OS-independent**, extending later is simple:
- **Linux native upgrade**: Optionally install `libpipewire-0.3-dev` and replace `pw-record`/`pw-play` pipes with direct `libpipewire` callbacks.
- **Windows**: Swap `pipewire_backend.cpp` for a **WASAPI loopback + multi-output** backend — keep the exact same C++ DSP core and HTML/CSS UI (or wrap `web/` inside Tauri/WebView2).
- **Phones**: Same web UI can join a C++ UDP/Opus LAN broadcast room or control Android LE Audio / Auracast.
