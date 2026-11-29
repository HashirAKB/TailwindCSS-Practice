# Virtual Training Camera — Build Plan

Execution plan for a Windows 10/11 virtual webcam + controller that plays recorded
video files as a live camera feed (and routes audio to a virtual microphone), used to
feed scenario footage into a client's camera-only application with the client's approval.

This document is written to be executed end-to-end by an agent in one go.

---

## 0. Hard constraints (do not change)

1. **Honest virtual device.** Friendly name `Virtual Training Camera`. Do NOT spoof
   physical hardware: no fake USB VID/PID, no fake vendor/model strings, no copying real
   webcam names, no attempts to hide the virtual flag Windows sets. If the target app
   rejects a virtual camera, the resolution is the client allowlisting it — not evasion.
2. **All C++** (C++20, MSVC). No Rust, no C#.
3. **Windows 10 (1809+) and Windows 11**, x64 OS. Apps/browsers on both must see the camera.
4. **No kernel drivers.** Audio goes through VB-Audio Virtual Cable (user installs it).
5. **Camera DLLs have zero third-party runtime deps** (they only read shared memory).
   FFmpeg is used only by the controller. Link the MSVC runtime statically (`/MT`)
   everywhere so no VC++ redistributable is needed.
6. Builds run on **GitHub Actions (windows-2022)**; the dev environment is Linux and
   cannot compile MSVC code. Keep portable code (shared-memory layout, scaler, test
   pattern, colour conversion) free of Windows headers so it can be unit-tested on Linux.
7. Plain, functional UI. No styling work.
8. Work on branch `ccr-304a6d19-mcmhc1`. Delete all existing Tailwind/React/Vite files
   first (`src/`, `public/`, `index.html`, `package*.json`, `*.config.js`, `.eslintrc.cjs`;
   rewrite `.gitignore` and `README.md`).

---

## 1. Architecture

```
 video files ─► vtc_controller.exe (C++, Win32 + Dear ImGui/DX11, FFmpeg)
                 │ decode ─► scale/letterbox to NV12 @ output res ─► shared frame buffer
                 │ decode audio ─► resample ─► WASAPI render ─► "CABLE Input" (VB-Cable)
                 ▼
   C:\ProgramData\VirtualTrainingCamera\frames.bin   (file-backed shared memory)
                 │
     ┌───────────┴─────────────────────────┐
     ▼                                     ▼
 vtc_mf.dll  (Win11, Media Foundation      vtc_ds.dll / vtc_ds32.dll (DirectShow
 virtual camera, loaded by Frame Server    source filter, x64 + x86, loaded in-process
 service as LOCAL SERVICE)                 by DirectShow apps; main path on Win10)
     ▼                                     ▼
 Camera app, Chrome/Edge (MF), MF apps     Chrome/Edge/Firefox on Win10, DShow desktop apps
```

Target apps select **"Virtual Training Camera"** as camera and **"CABLE Output"** as microphone.

---

## 2. Repository layout

```
CMakeLists.txt                 # root; options VTC_BUILD_CONTROLLER, VTC_BUILD_MF, VTC_BUILD_DS, VTC_BUILD_TESTS
CMakePresets.json              # x64-release, x86-release (DS only), linux-tests
cmake/ffmpeg.cmake             # imports prebuilt FFmpeg (see §8)
src/common/                    # portable (no <windows.h>)
  shared_frame.h/.cpp          # layout + seqlock writer/reader over a raw pointer
  nv12_scale.h/.cpp            # bilinear NV12 scale
  convert.h/.cpp               # NV12 -> YUY2, NV12 -> RGB24/RGB32 (BT.601 limited), bottom-up RGB for DShow
  test_pattern.h/.cpp          # moving colour bars + frame counter + clock
  no_signal.h/.cpp             # "Virtual Training Camera — no signal" card (simple built-in bitmap font)
  guids.h                      # all CLSIDs in ONE place (generate fresh GUIDs once)
src/win/                       # Windows-only helpers
  shared_mapping.h/.cpp        # open/create file mapping of frames.bin (writer & reader roles)
  log.h/.cpp                   # file log to %ProgramData%\VirtualTrainingCamera\logs\<module>.log (rotating, 1 MB)
src/vcam_mf/                   # Win11 Media Foundation virtual camera COM DLL
src/vcam_ds/                   # DirectShow source filter COM DLL (built x64 and x86)
src/register/vtc_register.cpp  # console tool: install/uninstall MF camera, check/enumerate
src/controller/                # vtc_controller.exe
third_party/baseclasses/       # DirectShow base classes, vendored (MIT) + LICENSE
third_party/imgui/             # Dear ImGui (MIT) pinned release, vendored + LICENSE
third_party/json/              # nlohmann/json single header (MIT), vendored + LICENSE
tests/                         # Linux-runnable unit tests (doctest or plain asserts)
installer/vtc.iss              # Inno Setup 6 script
installer/licenses/            # FFmpeg LGPL text, MIT texts
.github/workflows/build.yml
docs/TESTING.md                # manual test checklist for the user
README.md                      # install + usage for the user
```

---

## 3. Shared frame buffer (the contract between all components)

File: `C:\ProgramData\VirtualTrainingCamera\frames.bin`, fixed size, memory-mapped.
File-backed (not `Global\` named section) so a normal, non-elevated controller in the user
session and the Frame Server service (session 0, LOCAL SERVICE) can share it without
`SeCreateGlobalPrivilege`. Installer creates the folder with ACL: Users = Modify,
LOCAL SERVICE = Read, SYSTEM/Administrators = Full.

```c
#define VTC_MAGIC 0x31435456 /* 'VTC1' */
struct VtcHeader {            // 4096-byte aligned header page
  uint32_t magic, version;    // version = 1
  uint32_t width, height;     // current frame size (<= 1920x1080), even numbers
  uint32_t fps_num, fps_den;  // nominal, informative only
  uint32_t format;            // 1 = NV12 (only format in v1)
  uint32_t stride;            // == width
  volatile int64_t seq;       // seqlock counter; odd = write in progress
  volatile uint32_t latest_slot;     // 0..2
  volatile int64_t frame_index;      // increments per published frame
  volatile int64_t writer_heartbeat; // GetSystemTimeAsFileTime of last publish (100ns UTC)
  uint32_t writer_pid;
  uint8_t  reserved[...];
};
// followed by 3 slots, each 1920*1080*3/2 bytes (NV12 max), each 4096-aligned
```

Writer (controller): write into slot `(latest_slot+1)%3`, then `seq++` (odd), set
`latest_slot`, width/height, `frame_index++`, heartbeat, `seq++` (even). Use
`std::atomic_ref`/interlocked ops with release/acquire ordering.
Reader (camera DLLs): read seq (retry while odd), copy slot to private buffer, re-read seq;
retry up to 3 times on mismatch, else reuse previous frame. Triple buffering means the
copied slot is never the one being written in practice.

**Signal states in readers:** file missing / bad magic / heartbeat older than 2 s →
render `no_signal` card; otherwise latest frame. Readers never block and always deliver
at their own steady 30 fps clock (repeat latest frame if no new one; this also converts
any source frame rate to 30 fps).

Readers scale (bilinear NV12) when the shared frame size differs from the negotiated
output size, then convert to the negotiated pixel format.

---

## 4. Windows 11 camera — `vtc_mf.dll`

Model the structure on Simon Mourier's **VCamSample** (github.com/smourier/VCamSample, MIT):
read it before writing code; do not copy its GUIDs or name. Use WIL (vendored header-only
or via FetchContent) for COM/RAII.

- COM in-proc server, `DllRegisterServer`/`DllUnregisterServer` registering CLSID
  `CLSID_VtcMediaSourceActivate` under HKLM with `ThreadingModel=Both`.
- `Activator : IMFActivate` → creates `MediaSource`.
- `MediaSource : IMFMediaSourceEx, IMFGetService, IKsControl, IMFSampleAllocatorControl`
  - one stream, `IMFMediaStream2`
  - stream descriptor media types (each at 30/1 fps, progressive, square pixels):
    NV12 1280x720, NV12 1920x1080, NV12 640x480 (letterbox), RGB32 same three sizes.
  - `MF_DEVICESTREAM_STREAM_CATEGORY = PINNAME_VIDEO_CAPTURE`,
    `MF_DEVICESTREAM_STREAM_ID = 0`, `MF_DEVICESTREAM_FRAMESERVER_SHARED = 1`,
    `MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES = MFFrameSourceTypes_Color`.
  - `IKsControl`: return `HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND)` for all properties.
- Stream delivers samples on `RequestSample` using the allocator from
  `IMFSampleAllocatorControl` if provided, else `MFCreateSample`+`MFCreate2DMediaBuffer`;
  sample time = QPC-based 100ns, duration = 333333. Pace with a timer so delivery never
  exceeds 30 fps.
- Frame Server process has no UI and runs as LOCAL SERVICE: open `frames.bin` read-only,
  retry opening every 1 s if missing, log to ProgramData logs.

`vtc_register.exe` (needs admin, run by installer):
- `install`: if build ≥ 22000, `MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource,
  MFVirtualCameraLifetime_System, MFVirtualCameraAccess_AllUsers, L"Virtual Training Camera",
  CLSID string, {KSCATEGORY_VIDEO_CAMERA}, 1, &cam)` then `cam->Start(nullptr)`. Persisted by
  the system across reboots. Load `MFCreateVirtualCamera` dynamically from `mfsensorgroup.dll`
  so the exe still runs on Win10 (prints "MF virtual camera not supported, skipping").
- `uninstall`: create the same camera object and call `Remove()`.
- `check`: enumerate video capture devices via MF (`MFEnumDeviceSources`) and DirectShow
  (`CLSID_VideoInputDeviceCategory`), print names, exit code 0 if "Virtual Training Camera"
  is visible in each requested API. Used by installer logic and by the user for diagnostics.

---

## 5. DirectShow camera — `vtc_ds.dll` (x64) and `vtc_ds32.dll` (x86)

Primary path on Windows 10; also serves DirectShow-only apps on Windows 11. Built twice
(x64 and Win32) because 32-bit apps load only 32-bit filters.

- Based on vendored DirectShow base classes (`CSource`, `CSourceStream`).
- Filter `CLSID_VtcDirectShowSource`, registered with `IFilterMapper2::RegisterFilter`
  in `CLSID_VideoInputDeviceCategory`, merit `MERIT_DO_NOT_USE`, friendly name
  `Virtual Training Camera` on Win10; on Win11 the installer passes a flag so the name is
  `Virtual Training Camera (DirectShow)` to avoid two identical names in browsers.
  (Implement as: DllRegisterServer reads `HKLM\SOFTWARE\VirtualTrainingCamera\DsFriendlyName`
  if present.)
- Output pin implements `IAMStreamConfig` (GetNumberOfCapabilities/GetStreamCaps/SetFormat/
  GetFormat), `IKsPropertySet` (AMPROPSETID_Pin / PIN_CATEGORY_CAPTURE), `IAMPushSource`;
  filter implements `IAMFilterMiscFlags` (`AM_FILTER_MISC_FLAGS_IS_SOURCE`).
- Formats (VIDEOINFOHEADER, 30 fps, AvgTimePerFrame 333333): for each of 1280x720,
  1920x1080, 640x480: YUY2, NV12, RGB24 (bottom-up). Default/first = YUY2 1280x720
  (widest compatibility).
- `FillBuffer`: steady 30 fps using reference clock if set, else QPC; set sample times,
  `SetSyncPoint(TRUE)`, read shared frame, scale+convert into buffer.

---

## 6. Controller — `vtc_controller.exe`

Win32 window + Dear ImGui (DX11 backend). Single process, threads: UI, decode, audio.

**Playlist panel**
- Add files (multi-select dialog), add folder (recursive; .mp4 .mov .mkv .avi .webm .m4v .wmv),
  drag-and-drop files onto window, remove, clear, move up/down, double-click to play.
- Save/load playlist as `.m3u8`.
- Shows filename, duration, resolution, has-audio.

**Transport**
- Play, Pause, Stop, Previous, Next, seek bar (click to seek), elapsed/total time.
- Repeat mode: off / one / all. Shuffle toggle. "Gap between videos" (0–10 s; shows black
  frame during the gap, not no-signal).
- When stopped: publishes a black frame with heartbeat kept alive (so apps don't see
  "no signal"), option "Show test pattern when idle".

**Video output**
- Output size: 1280x720 (default) / 1920x1080 / 640x480. Fit: letterbox (default) / crop / stretch.
- Live preview of exactly what is written to the shared buffer (upload NV12 → texture via
  a simple pixel shader or convert to RGBA on CPU for preview; preview at ≤ 15 fps is fine).
- Status line: "Writing frames: 30.0 fps, frame #N" and camera install status (run the
  same enumeration as `vtc_register check` at startup; show warning if not found).

**Audio output**
- Device dropdown of WASAPI render endpoints; auto-select first one containing
  `CABLE Input`; warning banner + link text if VB-Cable is not installed.
- Source: Video audio / Background noise file / Both mixed / None.
- Background noise: pick an audio file (wav/mp3/flac/m4a via FFmpeg), loops seamlessly,
  own volume slider. Video audio volume slider.
- WASAPI shared mode, event-driven, render in the device mix format (swresample to it).

**Decode & sync**
- FFmpeg libavformat/libavcodec (software decode; multithreaded), libswscale to NV12 at
  output size with fit mode, libswresample for audio.
- Master clock = audio device position when the video has audio and audio source includes
  video audio; otherwise a steady QPC clock. Drop/repeat video frames against the master
  clock. Handle variable frame rate and rotation metadata (apply display matrix rotation).
- Corrupt/unsupported file: log, show error in playlist row, skip to next.

**Automation (for running hundreds of scenarios unattended)**
- CLI: `vtc_controller.exe [--playlist file.m3u8] [--play] [--repeat off|one|all]
  [--shuffle] [--size 720|1080|480] [--audio-device "<substring>"] [--noise file]
  [--minimized] [--exit-when-done]`.
- Log of what played and when to `%APPDATA%\VirtualTrainingCamera\playback-log.csv`
  (start time UTC, end time UTC, file path) so footage can be matched to app sessions.
- Settings persisted to `%APPDATA%\VirtualTrainingCamera\settings.json`.

---

## 7. Installer — `installer/vtc.iss` (Inno Setup 6)

- Output `VirtualTrainingCamera-Setup-<version>.exe`, `PrivilegesRequired=admin`,
  `ArchitecturesAllowed=x64compatible`, `ArchitecturesInstallIn64BitMode=x64compatible`,
  `MinVersion=10.0.17763`.
- Files → `{autopf}\VirtualTrainingCamera\`: controller + FFmpeg DLLs, `vtc_mf.dll`,
  `vtc_ds.dll`, `vtc_register.exe`; `vtc_ds32.dll` → `{autopf32}\VirtualTrainingCamera\`.
- Create `{commonappdata}\VirtualTrainingCamera\` and `logs\`; set ACL with `icacls`
  (Users:M, "NT AUTHORITY\LOCAL SERVICE":RX, inheritance on). Pre-create `frames.bin` at
  full size (controller also creates it if missing).
- Register:
  - Win11 (build ≥ 22000): `regsvr32 /s vtc_mf.dll`, `vtc_register.exe install`; set
    `DsFriendlyName` to `Virtual Training Camera (DirectShow)`; register DS filters only if
    task checkbox "Also add DirectShow camera for older apps" (default ON).
  - Win10: register DS x64 (`{sys}\regsvr32`) and x86 (`{syswow64}\regsvr32`) with plain name.
- Post-install: run `vtc_register.exe check` and show result; show page reminding to
  install VB-Audio Virtual Cable (link https://vb-audio.com/Cable/) if no CABLE device.
- Uninstall: `vtc_register.exe uninstall`, `regsvr32 /u` for all DLLs, delete ProgramData
  folder. Kill running controller first.
- Start menu + optional desktop shortcut for the controller. Include `licenses\`.

---

## 8. Dependencies (pin everything)

- **FFmpeg**: prebuilt **LGPL shared** win64 build from BtbN/FFmpeg-Builds GitHub releases,
  pinned to one dated `autobuild-YYYY-MM-DD-HH-MM` tag of a 7.x release branch
  (`ffmpeg-n7.1-latest-win64-lgpl-shared-7.1.zip` style asset from that dated tag), with
  SHA-256 verified in CI. Must be LGPL (not GPL) and dynamically linked; ship the license.
- Dear ImGui: pinned tagged release, vendored. nlohmann/json: pinned release, vendored.
- WIL: `microsoft/wil` pinned tag via CMake FetchContent (header-only).
- DirectShow base classes: vendored from `microsoft/Windows-classic-samples`
  (`Samples/Win7Samples/multimedia/directshow/baseclasses`), MIT, compile as static lib.
- GitHub Actions: pin `actions/checkout@v4`, `actions/upload-artifact@v4`,
  `actions/cache@v4`, `softprops/action-gh-release@v2` (or newer majors that exist).
- Inno Setup via `choco install innosetup --version=<pinned 6.x> -y`.

---

## 9. CI — `.github/workflows/build.yml`

Triggers: push to any branch, PRs, tags `v*`.
1. `linux-tests` job (ubuntu-latest): configure `linux-tests` preset, build & run `tests/`
   (seqlock round trip incl. concurrent writer/reader thread test, NV12 scale correctness,
   colour conversion known values, test pattern determinism).
2. `windows` job (windows-2022):
   - Download + verify FFmpeg (cache it).
   - Configure/build x64 Release (controller, MF, DS, register) with `/W4 /WX` on our code.
   - Configure/build Win32 Release (DS only).
   - `iscc installer\vtc.iss`.
   - Smoke test on runner: `regsvr32 /s` the DS DLLs, run `vtc_register check --ds`
     (DirectShow enumeration must list the camera), run controller headless
     `--self-test` (decodes a generated test clip made with `ffmpeg -f lavfi testsrc`,
     writes 60 frames to shared memory, verifies header) and a small test exe that
     instantiates the DS filter, connects to a Null Renderer graph, runs 2 s and asserts
     samples were produced. (MF camera can't be tested on the Server runner — skip.)
   - Upload installer + raw binaries as artifact `VirtualTrainingCamera-<sha>`.
   - On `v*` tag: create GitHub Release with the installer.

The executing agent cannot compile locally: push, then read Actions results
(GitHub MCP `actions_list` / `get_job_logs`) and fix until green. Run the Linux tests
locally before every push.

---

## 10. Execution order (single pass)

1. Clean repo (§0.8), add skeleton, CMake, presets, `.gitignore`, generate GUIDs into `guids.h`.
2. `src/common` + Linux tests → green locally.
3. CI workflow with Linux job + Windows job building an empty target → green.
4. `src/win` helpers, `vtc_ds` (x64+x86) + DS smoke test → green on CI.
5. `vtc_mf` + `vtc_register` → compiles on CI.
6. Controller: FFmpeg integration, decode → shared memory, then UI, audio, automation, self-test.
7. Installer + release step.
8. `README.md` (install, VB-Cable step, selecting devices in the target app, CLI usage,
   troubleshooting with logs and `vtc_register check`) and `docs/TESTING.md`.
9. Final: all CI green, artifact downloadable, commit and push.

---

## 11. Manual test checklist (goes into `docs/TESTING.md`; user runs it)

On a Windows 11 and a Windows 10 machine:
1. Install VB-Cable, reboot; run setup.exe; `vtc_register check` shows camera in MF (Win11) and DS.
2. Controller idle with test pattern → Windows Camera app (Win11) shows it.
3. Chrome and Edge: `https://webcamtests.com` or any getUserMedia test page — camera listed,
   video plays; microphone "CABLE Output" shows level when noise is playing.
4. Firefox: same.
5. Play an MP4, a MOV, an MKV, a WebM; pause/next/seek work; 720p and 1080p outputs.
6. Close controller → apps show "no signal" card within 2 s, no freeze/crash; reopen → resumes.
7. Run the target app: select camera + mic, run a full scenario playlist with `--exit-when-done`.
8. Uninstall → camera gone from all apps; reinstall works.
Report failures with `C:\ProgramData\VirtualTrainingCamera\logs\*` and `vtc_register check` output.

---

## 12. Known risks

- Target app may intentionally reject virtual cameras (Windows marks MF virtual cameras as
  virtual). Mitigation: client allowlists "Virtual Training Camera". No spoofing (§0.1).
- Unsigned binaries: SmartScreen warning on setup.exe; Windows Frame Server loads unsigned
  DLLs today but a future Windows policy could require signing → buy an OV code-signing
  certificate if that happens.
- Possible duplicate camera entries on Win11 (MF + DS) — mitigated by the "(DirectShow)" suffix
  and the installer checkbox.
- MF camera can only be verified on real Windows 11 hardware (not CI).
- VB-Cable is third-party donationware; confirm its licence terms for commercial use.

---

## 13. As built - deviations from this plan

Everything above was implemented; these are the places where the final code differs, and why.

| Plan said | As built | Why |
|---|---|---|
| MF camera offers NV12 **and** RGB32 | **NV12 only** (1280x720, 1920x1080, 640x480) | Frame Server converts NV12 for consumers; RGB32 stride/orientation conventions are a known source of upside-down/garbled frames and cannot be tested in CI. |
| FFmpeg pinned to a dated BtbN tag with fixed SHA-256 | Uses BtbN `latest` asset `ffmpeg-n8.1-latest-win64-lgpl-shared-8.1.zip`, **verified against the checksum file published with that release** | The release API for another repository is not reachable from the build sandbox, so a dated tag could not be discovered. Integrity is checked, reproducibility is not guaranteed. To pin: put a dated `autobuild-*` tag in `FFMPEG_NAME`/URL and a fixed hash in `.github/workflows/build.yml`. |
| `/W4 /WX` on our code | `/W4` everywhere; `-Wall -Wextra -Werror` on the GCC (Linux) build of the portable core | `/WX` without a local MSVC made every CI iteration brittle. |
| `vtc_ds32.dll` installed to `{autopf32}` | Installed to `{app}\x86\` | One install folder, simpler uninstall; `regsvr32` is path based. |
| DirectShow friendly name read from `HKLM\...\DsFriendlyName` | `regsvr32 /i:suffix` -> `DllInstall` registers `Virtual Training Camera (DirectShow)` | Avoids a 32/64-bit registry-view problem. |
| Inno Setup via `choco install --version` | Inno Setup preinstalled on the runner image is used | The image already ships a newer Inno Setup; choco refused the downgrade. |
| `CMakePresets.json` | Added (`linux-tests`, `x64-release`, `x86-release`) | - |
| Controller `--self-test` + DS graph test | Both implemented and run in CI; additionally the **installed** copy is smoke-tested after a silent install, then uninstalled | Proves the installer, registration, file layout and FFmpeg DLL shipping. |
| Engine described as a single module | Engine (`player.cpp`) and decoder are portable and sit behind `IFrameSink`/`IAudioSink`; tested on Linux and Windows with fake sinks | Transport/clock/shuffle/gap logic is where bugs hide; this makes it testable without a camera or sound card. |

### Verified in CI (windows-2022 + ubuntu-latest)
- Portable core unit tests (shared-memory seqlock incl. concurrent writer/reader, scaling, colour conversion, patterns): Linux + Windows.
- Decoder (probe, letterbox/crop/stretch, seek, audio, rotation metadata, noise decode) and playback engine (clocks, pause/seek, repeat, shuffle-order, next/prev, gaps, bad-file skipping, live resize): Linux (FFmpeg 8) + Windows (FFmpeg 8.1).
- DirectShow camera: register -> enumerate through `ICreateDevEnum` -> build a real DirectShow graph -> receive 30 fps of "no signal" frames, then live controller frames (content checked) -> `regsvr32` -> unregister.
- Controller headless self-test: decode -> shared memory -> read back (size, luma, heartbeat, frame count).
- Installer: built with Inno Setup, installed silently, camera visible, smoke tests pass against the installed registration, installed controller self-test passes, silent uninstall removes camera and files.

### NOT verifiable in CI (needs your Windows machines - see `docs/TESTING.md`)
- The **Windows 11 Media Foundation camera** (`vtc_mf.dll` + `vtc_register install`): it compiles and links, but Frame Server hosting needs a real Windows 11 client.
- Real browsers/apps (Camera app, Chrome/Edge/Firefox, the Nuance Labs app), real audio devices / VB-Cable, long-run drift, sleep/wake.
