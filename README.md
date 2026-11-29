# Virtual Training Camera

A Windows 10 / Windows 11 **virtual webcam and microphone feed**. It plays your pre-recorded video
files (and optional background noise, e.g. a fan) so that other applications - desktop apps and
browsers - see them as a normal camera and microphone.

It is meant for feeding recorded scenarios into software that only accepts "a camera", with the
knowledge and approval of whoever owns that software.

> **The camera is an honestly named virtual device** ("Virtual Training Camera"). It does **not** pretend to
> be physical hardware (no fake USB IDs or vendor names). Windows 11 itself flags it as a virtual camera.
> If a target application refuses virtual cameras, the supported fix is to have its vendor allow-list
> "Virtual Training Camera" - not to disguise it.

## What you get

| Piece | What it does |
|---|---|
| **Windows 11 camera** (`vtc_mf.dll`) | Native Media Foundation virtual camera. Visible in the Camera app, Chrome/Edge/Firefox, Teams/Zoom and other modern apps. |
| **DirectShow camera** (`vtc_ds.dll`, `vtc_ds32.dll`) | Windows 10 path (64-bit and 32-bit apps). On Windows 11 it is optional and appears as "Virtual Training Camera (DirectShow)" for older apps. |
| **Controller** (`vtc_controller.exe`) | Playlist player: pick videos, play/pause/seek/next, repeat/shuffle, gaps, 720p/1080p/480p output, live preview, audio routing, automation. |
| **Audio** | The controller plays video audio and/or a looping noise file into **VB-Audio Virtual Cable**, which other apps see as a microphone. |

```
videos --> controller (FFmpeg decode, scale to 30 fps) --> shared frame buffer --> camera DLLs --> apps / browsers
                         \--> audio --> VB-Audio Virtual Cable ("CABLE Input") --> "CABLE Output" microphone
```

## Install

1. **Install VB-Audio Virtual Cable once** (free, for the microphone part): <https://vb-audio.com/Cable/>
   (donationware - check its licence terms for commercial use). Reboot if it asks. Skip if you only need video.
2. Download `VirtualTrainingCamera-Setup-*.exe` (from the GitHub Actions run / release) and run it.
   - Windows SmartScreen will warn that the publisher is unknown (the installer is not code-signed):
     click **More info -> Run anyway**.
   - On Windows 11 you can tick "Also add a DirectShow camera" for older apps. On Windows 10 the DirectShow camera is always installed.
3. The installer ends by checking that the camera is visible. If it says it is not, restart the PC.

Uninstall from *Settings -> Apps* (this also removes the cameras).

## Use

1. Start **Virtual Training Camera Controller** (Start menu).
2. **Add files...** / **Add folder...** (or drag & drop) - MP4, MOV, MKV, AVI, WebM, M4V, WMV.
3. Press **Play** (or double-click a row). The preview shows exactly what the camera outputs.
4. In your **target application**, choose camera **"Virtual Training Camera"** and (if you want audio) microphone **"CABLE Output (VB-Audio Virtual Cable)"**.
   - Browsers: allow camera/microphone for the page, then pick the devices in the page or the browser's permission bar.
   - Start the controller *before* or *after* the app - the camera shows a "NO SIGNAL" card whenever the controller is not running and switches to your video as soon as it plays.

### Controller features

- **Transport:** Play/Pause, Stop, Prev, Next, seek bar, repeat off/one/all, shuffle, **gap** between videos (0-10 s of black).
- **Output:** 1280x720 (default) / 1920x1080 / 640x480 at 30 fps; fit = letterbox / crop / stretch. Source frame rates are converted to 30 fps; display rotation metadata is honoured.
- **Idle:** when stopped, the camera shows black (or a test pattern if you tick the option) so apps never see a dead camera.
- **Audio source:** *Video audio*, *Background noise file* (loops; wav/mp3/flac/m4a...), *Both mixed*, or *None*. Separate volume sliders. Noise plays continuously, independent of video playback.
- **Audio device:** auto-selects "CABLE Input"; you can pick another device.
- **Playlists:** save/load `.m3u8`. The current playlist and all settings are remembered between runs.

### Command line (unattended runs)

```
vtc_controller.exe [files...] [--playlist list.m3u8] [--play] [--repeat off|one|all] [--shuffle]
                   [--size 720|1080|480] [--audio-device "CABLE Input"] [--noise fan.wav]
                   [--minimized] [--exit-when-done] [--no-audio]
```

Example: run a scenario list once, minimized, and quit afterwards:

```
vtc_controller.exe --playlist scenarios.m3u8 --play --size 720 --noise fan.wav --minimized --exit-when-done
```

Every played video is logged to `%APPDATA%\VirtualTrainingCamera\playback-log.csv`
(`start_utc,end_utc,file`) so footage can be matched to sessions in the target application.

### Files and logs

| Path | Purpose |
|---|---|
| `C:\ProgramData\VirtualTrainingCamera\frames.bin` | Shared frame buffer between controller and cameras |
| `C:\ProgramData\VirtualTrainingCamera\logs\*.log` | Camera DLL / controller logs (send these when reporting a problem) |
| `%APPDATA%\VirtualTrainingCamera\settings.json` | Controller settings |
| `%APPDATA%\VirtualTrainingCamera\playback-log.csv` | What played when |

## Troubleshooting

- **Camera not listed in an app:** run `"C:\Program Files\VirtualTrainingCamera\vtc_register.exe" check` (Command Prompt).
  It lists the cameras Windows exposes through Media Foundation (Win 11) and DirectShow and says whether ours is visible.
  Restart the app (and the PC if needed).
- **Windows 10:** only DirectShow-based apps and browsers see the camera. Apps built purely on Media Foundation / UWP
  (e.g. the Windows Camera app) cannot list DirectShow virtual cameras on Windows 10 - that is a Windows limitation. Chrome, Edge and Firefox work.
- **Black or "NO SIGNAL" in the app:** the controller must be running and playing (or idle). Check the controller status line: *Camera feed: writing, 30 fps*.
  If it says it cannot open `frames.bin`, re-run the installer (it sets folder permissions).
- **No microphone audio:** confirm VB-Cable is installed, the controller says *Playing to: CABLE Input*, and the target app uses *CABLE Output*.
- **App rejects the camera as "virtual":** ask the app's vendor to allow-list "Virtual Training Camera".
- **Camera still visible after uninstall:** run `vtc_register.exe uninstall` as administrator, then restart.

## Build from source

CI (`.github/workflows/build.yml`) builds everything on `windows-2022` and uploads the installer as an artifact:

- Portable core, decoder and playback engine are unit-tested on Linux **and** Windows (`tests/`).
- DirectShow camera is exercised end to end on the runner (register -> enumerate -> run graph -> receive frames).
- The installer is installed silently, checked, smoke-tested and uninstalled on the runner.
- The Windows 11 Media Foundation camera is compiled but **can only be verified on a real Windows 11 PC** (see `docs/TESTING.md`).

Local build (Visual Studio 2022, CMake 3.24+, an extracted FFmpeg *LGPL shared* build):

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DVTC_BUILD_DS=ON -DVTC_BUILD_MF=ON -DVTC_BUILD_REGISTER=ON ^
      -DVTC_BUILD_CONTROLLER=ON -DVTC_FFMPEG_ROOT=C:\path\to\ffmpeg-n8.1-latest-win64-lgpl-shared-8.1
cmake --build build --config Release
cmake -S . -B build32 -G "Visual Studio 17 2022" -A Win32 -DVTC_BUILD_DS=ON -DVTC_BUILD_TESTS=OFF
cmake --build build32 --config Release --target vtc_ds
iscc /DBinDir=build\bin\Release /DBinDir32=build32\bin\Release /DFfmpegBin=C:\path\to\ffmpeg\bin installer\vtc.iss
```

Architecture, constraints and design notes are in [`PLAN.md`](PLAN.md).

## Licences

- This project: see repository.
- FFmpeg (LGPL, dynamically linked, unmodified binaries from BtbN/FFmpeg-Builds): `licenses/ffmpeg-LGPL-LICENSE.txt`.
  *The CI downloads the current `n8.1` "latest" build and verifies it against the checksum published with that release; it is not pinned to a single dated build.*
- Dear ImGui (MIT), nlohmann/json (MIT), Microsoft DirectShow base classes (MIT): see `third_party/` and `licenses/`.
- VB-Audio Virtual Cable is a separate third-party product and is **not** bundled.
