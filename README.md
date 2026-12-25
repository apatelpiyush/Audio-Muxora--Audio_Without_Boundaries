<p align="center">
  <img src="assets/logo.png" width="108" alt="Audio-Muxora logo" />
</p>

<h1 align="center">Audio-Muxora — Audio Without Boundaries</h1>

<p align="center">
  Play audio across multiple speakers, headphones, and earbuds at the same time — in sync, with no echo.<br />
  Works on <strong>Linux</strong>, <strong>Windows</strong>, and <strong>Android</strong>.
</p>

---

## Features
- **Multi-Output Audio:** Send sound to Bluetooth headphones, earbuds, USB DACs, wired speakers, and HDMI outputs together.
- **Zero-Echo Delay Sync (0–1000 ms):** Hold back faster devices smoothly with no pops or restarts so everything hits your ears together.
- **Auto-Align + Sync Ping:** One-tap starting estimate, plus 3 crisp clicks so you can lock sync by ear.
- **Independent Volume (0–150%) & Mute:** Soft limiter protects your speakers and ears above 100%.
- **Latency Modes:** `Ultra-Low` (~10 ms), `Low` (~20 ms), `Balanced` (~40 ms), and `Auto`.
- **Clean Studio-Rack UI:** Calm charcoal & amber theme, **green/red** enable switches, Home + Guide menu, and live stereo level meters.
- **Lightweight & Dependency-Free:** Pure C++20 + HTML/CSS/JS on desktop; native Java + WebView APK (**~90 KB**) on Android.

---

## Easy Install (No Coding Needed)

Grab the latest files from the **[Releases page](https://github.com/apatelpiyush/Audio-Muxora--Audio_Without_Boundaries/releases)**:

- **Windows 10 / 11:**
  1. Download **`Audio-Muxora.exe`**.
  2. Double-click to open *(no installer or extra files needed)*.
  3. Toggle ON the devices you want → click **Start Muxing**.
  > **Tip:** To control *every* speaker independently (including your laptop's built-in speakers), install the free **VB-Cable** driver and set **`CABLE Input`** as your Windows default playback device.

- **Android (10+):**
  1. Download **`Audio-Muxora.apk`** on your phone.
  2. Tap it to install *(if asked, allow "Install unknown apps" for your browser/file manager)*.
  3. Open **Audio-Muxora**, grant Audio/Bluetooth permissions, switch ON your devices, and tap **Start Muxing**.
  > **Bluetooth note:** Most phones limit Classic Bluetooth to 1 active headset unless they support Dual Audio or LE Audio / Auracast (check **Menu → Guide → This Phone's Capabilities**).

- **Linux (Ubuntu / PipeWire):**
  Open a terminal and paste these 3 lines:
  ```bash
  git clone https://github.com/apatelpiyush/Audio-Muxora--Audio_Without_Boundaries.git
  cd Audio-Muxora--Audio_Without_Boundaries
  bash build_and_run.sh --open
  ```
  It builds automatically and opens `http://127.0.0.1:8787` in your browser.
  > **Bluetooth note:** Most laptop Bluetooth chips allow **2 Bluetooth audio devices** at once in firmware. Mix those with wired/USB/HDMI speakers, or add a cheap USB Bluetooth dongle for 3–4+ BT devices.

---

## Verify Downloads (SHA-256)

You can verify downloaded release files haven't been tampered with:

| File | SHA-256 |
| --- | --- |
| `Audio-Muxora.apk` | `dc6a942485d483dcb29d36c478141ea7155c1fca3cd95eb734255ff0afa3ce41` |
| `Audio-Muxora.exe` | `f481571120ab300b76736b9ea73fe083e0c1fe7de6c495ea1cea2d0c06bb1110` |

**Android APK signing certificate:**
- **Signer DN:** `CN=Audio-Muxora, O=Piyush, C=IN`
- **Certificate SHA-256:** `2662fcae7de4b3ea895b07f7cccfcf2312cc13f71121e114717a016c11799691`

```bash
# Linux / macOS
sha256sum Audio-Muxora.apk
apksigner verify --print-certs Audio-Muxora.apk
```
```powershell
# Windows (PowerShell)
Get-FileHash Audio-Muxora.exe -Algorithm SHA256
```

---

## How to Use (3 Steps)
1. Switch **ON** (green) every speaker or headphone you want to use.
2. Click **Start Muxing**.
3. Play any music or video. If you hear an echo, tap **Auto-Align**, then **Sync Ping**, and nudge the faster device's **Delay** slider until the double-click snaps into one crisp click.

---

## Build from Source (For Developers)

```bash
git clone https://github.com/apatelpiyush/Audio-Muxora--Audio_Without_Boundaries.git
cd Audio-Muxora--Audio_Without_Boundaries
```

### Linux (requires `g++` C++20 + PipeWire)
```bash
make && make test          # Build engine & run C++20 DSP unit tests (7/7)
./build_and_run.sh --open  # Build & launch Web UI
```

### Windows (requires CMake + MinGW-w64 or Visual Studio Build Tools)
Run `build_windows.bat` or build manually:
```bat
cmake -B build\win -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build\win
build\win\test_dsp.exe
build\win\Audio-Muxora.exe
```
Produces a standalone statically linked `Audio-Muxora.exe` (~4.2 MB, embedded WebView2 UI, no external DLLs).

### Android (requires Java 11+ & Android SDK 34 build-tools)
```bash
bash android/build_apk.sh
adb install -r build/android/Audio-Muxora.apk
```
Produces a signed ~90 KB APK (`build/android/Audio-Muxora.apk`).

---

## Architecture

```text
  Linux:    PipeWire virtual sink (pw-record / pw-play)  ─┐
  Windows:  WASAPI loopback + MMCSS Pro Audio threads    ─┼─► Real-Time DSP Core
  Android:  AudioPlaybackCapture + AudioTrack routing    ─┘   • Delay Lines (0–1000 ms, 10 ms crossfade)
                                                              • Gain/Mute Ramps + tanh Soft Limiter
                                                              • 3-Pulse Sync Ping + RMS/Peak Metering
                                                              • Studio-Rack UI (Web / WebView2 / Android)
```

| Path | Responsibility |
| --- | --- |
| `engine/engine.hpp` | Cross-platform `IAudioEngine` interface |
| `engine/audio_dsp.hpp` | Lock-free SPSC ring buffer, delay line, gain ramp, limiter, sync ping, meter |
| `engine/audio_convert.hpp` | Float32 / Int16 / Int24 / Int32 converter, downmixer, 44.1 ↔ 48 kHz resampler |
| `engine/pipewire_backend.*` | Linux PipeWire backend |
| `engine/wasapi_backend.*` | Windows WASAPI loopback + PnP Bluetooth detection |
| `engine/desktop_app_win.*` | Standalone Windows WebView2 window wrapper |
| `engine/http_server.*` | Cross-platform HTTP/1.1 server (POSIX / Winsock2) + embedded asset serving |
| `web/` | Desktop studio-rack UI (2-column device table, Home + Guide) |
| `android/` | Standalone Android app (`MuxEngine`, `MuxService`, `MainActivity`, 1-col UI, `build_apk.sh`) |
| `tests/test_dsp.cpp` | C++20 unit tests (`CHECK()` macro, always active in Release mode) |

---

## Roadmap
- [x] **v1.0**: Linux PipeWire + C++20 DSP core + studio UI
- [x] **v1.1**: Windows WASAPI + standalone WebView2 `Audio-Muxora.exe` + PnP BT detection
- [x] **v1.2**: Standalone Android APK (1-col UI, left drawer, anti-echo, A2DP standby & LE Audio/Auracast detection)
- [ ] **Future spin-off (`INTRAConnect`)**: Cross-device Wi-Fi / Hotspot audio sync mesh across unlimited phones and laptops (zero Bluetooth limits, zero root)

---

## License

Licensed under the **[GNU General Public License v3.0 (GPL-3.0)](LICENSE)** — Copyright (C) 2026 **Piyush A Patel** ([@apatelpiyush](https://github.com/apatelpiyush)).

- **Free to use, study, share, and modify** for any purpose.
- **Attribution required:** Keep the original copyright notice and credit/tag **Piyush A Patel (`@apatelpiyush`)**.
- **Same license (copyleft):** Any modified or derivative version you distribute **must** also be licensed under **GPL-3.0** with source code included.

*Third-party notices: `third_party/webview/webview/webview.h` is licensed under the MIT License (see `third_party/webview/webview/LICENSE`), and `third_party/webview2/` contains Microsoft WebView2 SDK headers under their respective license terms.*
