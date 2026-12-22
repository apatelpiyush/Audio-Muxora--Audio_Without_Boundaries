# Audio-Muxora — Audio Without Boundaries

Cross-platform, low-latency multi-device audio router built with a **C++20 real-time DSP engine** + clean **HTML/CSS/JS studio console UI** served locally at `http://127.0.0.1:8787`.

Route system audio simultaneously to **Bluetooth headphones, earbuds, USB DACs, wired speakers, and HDMI displays** with **live click-free millisecond delay compensation** and independent per-device volume/mute.

## Highlights
- **Zero external UI/framework deps:** Pure C++20 core + vanilla HTML5/CSS3/JS served directly from the compiled binary.
- **Studio-Rack Web UI (`web/`):**
  - Muted warm-charcoal acoustic theme with sharp architectural framing and **green/red** enable switches
  - **Start Muxing / Stop Muxing** master control with live stereo VU/peak meter and real-time DSP telemetry
  - **Hamburger menu (`☰`)** with **Home** mixer and a beginner-friendly **Guide** page
  - **Unified 2-column device table** that expands row-by-row as you connect more devices
  - Live **Auto-Align**, **Sync Ping**, latency presets (`Ultra-Low`, `Low`, `Balanced`, `Auto`), and `-5 / -1 / +1 / +5 ms` delay nudges
- **Real-time C++20 DSP (`engine/audio_dsp.hpp`, `engine/audio_convert.hpp`):**
  - Lock-free **SPSC ring buffer** per output branch (a stalled Bluetooth link never freezes wired speakers)
  - Independent **0–1000 ms stereo delay lines** with **10 ms click-free crossfade** when dragging sliders live
  - **~8 ms smoothed volume (0–150%) & mute ramps** (zero zipper noise)
  - **`tanh` soft-clip limiter** above 0.92
  - **3-pulse sync-ping click generator** mixed straight onto the master bus
  - **Real-time stereo RMS + peak meters**
  - **PCM16 / PCM24 / PCM32 / Float32 conversion, mono/5.1/7.1 downmix & 44.1 ↔ 48 kHz streaming linear resampler**
- **Cross-platform embedded HTTP/JSON server (`engine/http_server.cpp`):** POSIX sockets on Linux, **Winsock2** on Windows.

---

## Linux (Ubuntu / PipeWire)

```bash
cd "/home/piyush-a-patel/Windows/Piyush/Projects/[C,C++]/Audio-Muxora"

# Build & run C++20 DSP tests
make && make test

# Build & launch Web UI in your browser (or use: bash build_and_run.sh --open)
./build_and_run.sh --open
```

1. Toggle ON the devices you want in the **Connected Output Devices** table.
2. Click **Start Muxing**.
3. Play audio. If two devices echo, click **Auto-Align**, then **Sync Ping**, and nudge the faster device's **Delay** slider until the double-click snaps into one crisp click.
4. Click **Stop Muxing** (or press `Ctrl+C`) to cleanly restore your previous default output.

> **Bluetooth limit note:** Most built-in laptop Bluetooth chips cap Classic A2DP audio at **2 simultaneous Bluetooth devices** in firmware. You can mix those 2 with wired/USB/HDMI right away, or plug in a second cheap USB Bluetooth dongle to run 3–4+ BT devices at once.

---

## Windows 10 / 11 (WASAPI)

Requires **CMake** and either **Visual Studio Build Tools (MSVC C++20)** or **MinGW-w64**.

### One-click build & run
```bat
build_windows.bat
```

### Or build manually with CMake
```bat
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
build\Release\test_dsp.exe
build\Release\multiaudio_engine.exe --open
```

### Windows Loopback Tip (Preventing Feedback)
- **Without a virtual cable:** Audio-Muxora captures your Windows default playback endpoint in **WASAPI loopback mode** and routes it to all *other* enabled outputs (e.g. Bluetooth headphones + USB speaker). To prevent infinite feedback, it automatically skips routing back into the exact endpoint being captured.
- **To route to ALL speakers including your built-in ones:** Install a free virtual audio cable (like **VB-Cable**) and set **`CABLE Input`** as your Windows default playback device. Audio-Muxora automatically detects it as a clean virtual capture source so every physical output can be toggled freely.

---

## Architecture

```text
  Linux:   PipeWire virtual sink (pw-record / pw-play) ─┐
  Windows: WASAPI loopback + per-device MMCSS threads  ─┤
                                                        ▼
                        ┌─────────────────────────────────────┐
                        │       C++20 Real-Time Engine        │
                        │  • PCM Normalize + Resampler        │
                        │  • Sync Ping Mixer + RMS/Peak       │
                        │  • Per-Device DelayLine + Limiter   │
                        │  • HTTP/JSON API (127.0.0.1:8787)   │◄──► HTML/CSS/JS Studio UI
                        └─────────────────────────────────────┘
```

| Path | Responsibility |
| --- | --- |
| `engine/engine.hpp` | Cross-platform `IAudioEngine` interface |
| `engine/audio_dsp.hpp` | Lock-free SPSC ring buffer, delay line, gain ramp, limiter, sync ping, meter |
| `engine/audio_convert.hpp` | Float32 / Int16 / Int24 / Int32 converter, downmixer, streaming linear resampler |
| `engine/pipewire_backend.*` | Linux PipeWire backend |
| `engine/wasapi_backend.*` | Windows WASAPI loopback + per-device Pro Audio render threads |
| `engine/http_server.*` | Cross-platform HTTP/1.1 server (POSIX sockets / Winsock2) |
| `web/` | Studio-rack UI (`index.html`, `style.css`, `app.js`) with Home + Guide pages |
| `tests/test_dsp.cpp` | C++20 unit tests (7/7 passing on Linux) |
| `CMakeLists.txt` / `build_windows.bat` | Windows & cross-platform build scripts |
| `Makefile` / `build_and_run.sh` | Fast Linux build & launch scripts |

## Roadmap
- [x] **v1.0**: Linux PipeWire + C++20 DSP core + HTML/CSS/JS studio UI
- [x] **v1.1**: Windows WASAPI backend + CMake + Winsock2 server + PCM converter/resampler + studio-rack 2-column UI & Guide page
- [ ] **v1.2**: Persistent config across restarts & adaptive clock-drift compensation
- [ ] **v2.0**: Phones (LE Audio / Auracast + local Wi-Fi Opus broadcast room)
