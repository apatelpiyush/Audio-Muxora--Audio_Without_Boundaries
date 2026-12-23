<p align="center">
  <img src="assets/logo.svg" alt="Audio-Muxora logo" width="96" height="96" />
</p>

<h1 align="center">Audio-Muxora — Audio Without Boundaries</h1>

<p align="center">
  Cross-platform, low-latency multi-device audio router built with a <strong>C++20 real-time DSP engine</strong> + clean <strong>HTML/CSS/JS studio console UI</strong> — running as a <strong>standalone native WebView2 desktop app (<code>Audio-Muxora.exe</code>) on Windows</strong> and via local studio console (<code>http://127.0.0.1:8787</code>) on Linux.
</p>

Route system audio simultaneously to **Bluetooth headphones, earbuds, USB DACs, wired speakers, and HDMI displays** with **live click-free millisecond delay compensation** and independent per-device volume/mute.

## Highlights
- **Zero external UI/framework deps:** Pure C++20 core + vanilla HTML5/CSS3/JS served directly from the compiled binary.
- **Standalone Windows Desktop App (`v1.1.0`):**
  - Single-file, statically linked **`Audio-Muxora.exe`** (~4.15 MB) — no console window, no browser tabs, no extra `web\` folder, no DLLs, no `PATH` setup
  - Native **Microsoft Edge WebView2** window with dark title bar, custom studio waveform icon, and clean shutdown on close (uses built-in WebView2 loader — no `WebView2Loader.dll`)
  - Embedded `web/` assets compiled straight into the binary via pure CMake (`cmake/embed_web.cmake`)
  - Accurate **Windows PnP bus detection (`cfgmgr32`)** for Bluetooth (`BTHENUM` A2DP / `BTHHFENUM` HFP / `BTHLE`), USB, HDMI/DisplayPort, and Virtual devices so **Auto-Align** works reliably across any brand
  - Optional `--server` / `--open` flags still supported for headless or browser mode
- **Studio-Rack UI (`web/`):**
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

## Windows 10 / 11 (WASAPI Standalone App)

### Download & Run (No Build Needed)
Download **`Audio-Muxora.exe`** from the [**v1.1.0 GitHub Release**](https://github.com/apatelpiyush/Audio-Muxora--Audio_Without_Boundaries/releases/tag/v1.1.0) and double-click it.
- Built-in **Microsoft Edge WebView2 Runtime** is required (preinstalled on Windows 11).
- No extra DLLs, no `web\` folder, and no console window — closing the window cleanly stops the audio engine.
- Optional CLI flags: `Audio-Muxora.exe --open` (open in browser) or `Audio-Muxora.exe --server` (headless API server).

### Build From Source
Requires **CMake** and either **MinGW-w64** (`C:\mingw64\bin` auto-detected by `build_windows.bat`) or **Visual Studio Build Tools (MSVC C++20)**. WebView2 & `webview` 0.12.0 headers are bundled under `third_party/`.

#### One-click build & run
```bat
build_windows.bat
```

#### Or build manually with CMake (MinGW-w64 + Ninja)
```bat
set PATH=C:\mingw64\bin;%PATH%
cmake -B build\win -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_RC_COMPILER=C:/mingw64/bin/windres.exe
cmake --build build\win
build\win\test_dsp.exe
build\win\Audio-Muxora.exe
```

#### Or build with Visual Studio (MSVC)
```bat
cmake -B build\win -DCMAKE_BUILD_TYPE=Release
cmake --build build\win --config Release
build\win\Release\test_dsp.exe
build\win\Release\Audio-Muxora.exe
```

### Windows Loopback Tip (Preventing Feedback)
- **Without a virtual cable:** Audio-Muxora captures your Windows default playback endpoint in **WASAPI loopback mode** and routes it to all *other* enabled outputs (e.g. Bluetooth headphones + laptop speakers). To prevent infinite feedback, it automatically skips routing back into the exact endpoint being captured (so if your 3.5mm external speaker shows as `Headphones (Realtek(R) Audio)` and is set as Default, it continues playing directly from Windows while Audio-Muxora clones to other outputs).
- **To route to ALL speakers including your default one (full independent volume/mute/delay):** Install a free virtual audio cable (like **VB-Cable**) and set **`CABLE Input`** as your Windows default playback device. Audio-Muxora automatically detects it as a clean virtual capture source so every physical output can be toggled freely.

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
                        └─────────────────────────────────────┘     (WebView2 app on Windows)
```

| Path | Responsibility |
| --- | --- |
| `engine/engine.hpp` | Cross-platform `IAudioEngine` interface |
| `engine/audio_dsp.hpp` | Lock-free SPSC ring buffer, delay line, gain ramp, limiter, sync ping, meter |
| `engine/audio_convert.hpp` | Float32 / Int16 / Int24 / Int32 converter, downmixer, streaming linear resampler |
| `engine/pipewire_backend.*` | Linux PipeWire backend (kept separate from Windows) |
| `engine/wasapi_backend.*` | Windows WASAPI loopback + per-device Pro Audio render threads + PnP bus detection |
| `engine/desktop_app_win.*` | Windows-only native WebView2 desktop window & dark chrome/icon integration |
| `engine/http_server.*` | Cross-platform HTTP/1.1 server (POSIX sockets / Winsock2) with optional embedded assets |
| `cmake/embed_web.cmake` | Pure CMake generator embedding `web/` assets into `Audio-Muxora.exe` |
| `windows/` | Windows app icon (`app.ico`) and resource script (`app.rc`) |
| `third_party/` | Bundled Windows headers (`webview` 0.12.0 + `Microsoft.Web.WebView2`) |
| `web/` | Studio-rack UI (`index.html`, `style.css`, `app.js`) with Home + Guide pages |
| `tests/test_dsp.cpp` | C++20 unit tests (always-active `CHECK` assertions in Debug & Release) |
| `CMakeLists.txt` / `build_windows.bat` | Windows standalone & cross-platform build scripts |
| `Makefile` / `build_and_run.sh` | Fast Linux build & launch scripts |

## Roadmap
- [x] **v1.0**: Linux PipeWire + C++20 DSP core + HTML/CSS/JS studio UI
- [x] **v1.0.1**: Studio-rack 2-column UI & beginner-friendly Guide page
- [x] **v1.1.0**: Standalone single-file Windows app (`Audio-Muxora.exe` via WebView2 + embedded `web/` + static link + icon), Windows PnP Bluetooth/USB/HDMI detection for Auto-Align, WASAPI thread-safety/diagnostics, Release-safe DSP tests, and idle sync-ping fix
- [ ] **v1.2**: Persistent config across restarts & adaptive clock-drift compensation
- [ ] **v2.0**: Phones (LE Audio / Auracast + local Wi-Fi Opus broadcast room)
