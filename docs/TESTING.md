# Manual test checklist

CI proves the code builds, the portable logic works, the DirectShow camera delivers frames in a real
Windows graph, and the installer installs/uninstalls cleanly on a Windows Server runner. What it **cannot**
prove: the Windows 11 Media Foundation camera, real browsers/apps, real audio devices, and the target
application. Please run this list on **one Windows 11 and one Windows 10 machine** and report failures
with the logs listed at the bottom.

Prepare: a short MP4 with sound, a second video (MOV or MKV), a noise file (WAV/MP3).
Install VB-Audio Virtual Cable and reboot.

## A. Install

| # | Step | Expected |
|---|------|----------|
| A1 | Run `VirtualTrainingCamera-Setup-*.exe` (SmartScreen: More info -> Run anyway) | Installs; final dialog does not say "not visible" |
| A2 | Command Prompt: `"C:\Program Files\VirtualTrainingCamera\vtc_register.exe" check` | Win 11: `MF: ... VISIBLE` and `DS: ... VISIBLE`. Win 10: `DS: ... VISIBLE`. Exit code 0 |
| A3 | Start the controller | Status shows "Camera ... is registered and visible" and "Camera feed: writing ... 30 fps" |

## B. Camera in applications (controller open, **idle**)

| # | Step | Expected |
|---|------|----------|
| B1 | Win 11: open **Camera** app, switch camera to "Virtual Training Camera" | "NO SIGNAL" / black card, steady, no freezes |
| B2 | Chrome: <https://webcamtests.com> (or any getUserMedia test) -> allow camera | "Virtual Training Camera" listed; picture shown |
| B3 | Edge: same | Same |
| B4 | Firefox: same | Same |
| B5 | Win 10: (Camera app will NOT list it - expected). Check a DirectShow/browser app instead | Visible in Chrome/Edge/Firefox |
| B6 | Tick *Show test pattern when idle* | Colour bars with moving block and frame counter appear in the app |

## C. Playback

| # | Step | Expected |
|---|------|----------|
| C1 | Add the MP4, press Play | Video appears in the app within ~1 s; preview matches |
| C2 | Pause / Play / Stop | Pause freezes the picture (app stays live); Stop returns to idle picture |
| C3 | Seek bar to the middle | Playback continues from there, audio in sync |
| C4 | Add the MOV/MKV and WebM (if available); Next / Prev; double-click rows | Each plays; unsupported file shows a red error and is skipped |
| C5 | Repeat one / all, Shuffle, Gap = 3 s | Behaves accordingly; gap shows black |
| C6 | Output size 1920x1080, then 640x480; Fit = Letterbox / Crop / Stretch | App picture changes accordingly without restarting the app (some apps need re-selecting the camera) |
| C7 | A phone video recorded sideways/rotated | Displayed upright |

## D. Audio

| # | Step | Expected |
|---|------|----------|
| D1 | Controller shows "Playing to: CABLE Input" | Yes (else pick the device) |
| D2 | In a browser mic test (e.g. <https://webcamtests.com/microphone-test>) choose "CABLE Output" | Level meter moves while the video plays (Audio source = Video audio) |
| D3 | Audio source = Background noise file, pick the noise file | Continuous noise on the microphone even when video is stopped/paused; loops without gaps/crashes |
| D4 | Audio source = Both | Video sound plus noise; sliders change the balance |
| D5 | Lip-sync check with a clap in the video | Sound and picture aligned (within ~100 ms) |

## E. Robustness

| # | Step | Expected |
|---|------|----------|
| E1 | Close the controller while an app shows the camera | Within ~2 s the app shows the "NO SIGNAL" card (no freeze/crash) |
| E2 | Reopen the controller and play | App picture resumes |
| E3 | Start a second controller | Message "already running" |
| E4 | Leave a 30-minute playlist running (repeat all) | No growth in memory, no drift between picture and sound |
| E5 | Sleep/wake the PC while playing | Controller still publishes after wake (restart it if not - report) |

## F. Unattended run

```
"C:\Program Files\VirtualTrainingCamera\vtc_controller.exe" --playlist scenarios.m3u8 --play --minimized --exit-when-done --noise fan.wav
```
Expected: plays the whole list, exits at the end; `%APPDATA%\VirtualTrainingCamera\playback-log.csv` has one line per video with UTC times.

## G. The target application (Nuance Labs app)

| # | Step | Expected |
|---|------|----------|
| G1 | In the app's permission/device screen, choose "Virtual Training Camera" (and "CABLE Output" mic) | Listed and selectable |
| G2 | Run a scenario | App receives picture/sound |
| G3 | If the app says no real camera / shows nothing | Do **not** work around it. Send the exact message to the app's vendor and ask them to allow-list the virtual camera "Virtual Training Camera" |

## H. Uninstall

Settings -> Apps -> Virtual Training Camera -> Uninstall. Then `vtc_register check` reports not visible; the camera is gone from all apps; reinstall works.

## What to send when something fails

- Windows version (`winver`), 32/64-bit app involved, which app/browser.
- `vtc_register.exe check` output.
- Files from `C:\ProgramData\VirtualTrainingCamera\logs\` (`vtc_mf.log`, `vtc_ds.log`, `vtc_controller.log`).
- `%APPDATA%\VirtualTrainingCamera\settings.json`.
