# OpenMic

OpenMic is an ultra-lightweight native Windows (C++20 Win32) voice-activated Push-to-Talk utility built for competitive games (Deadlock, CS2, Overwatch, Valorant, Apex Legends, Marvel Rivals). It combines a zero-allocation click-filtering DSP VAD with instant physical-key toggle mute, synthesized audio cues, and a dark hardware studio panel.

## Features
- **Smart Click-Filtering VAD:** 80 Hz Butterworth high-pass, vocal-band vs. high-frequency transient split, crest-factor mechanical keyboard click rejection, dual-threshold hysteresis, hold tail, max-hold watchdog, and 3-second ambient auto-calibration.
- **Game-Safe Input Engine:** Dedicated low-level hook thread (`WH_KEYBOARD_LL` + `WH_MOUSE_LL`), Target Games focus scoping, same-key PTT/Mute intercept, printable-key Chat-Guard (`Enter`/`Esc`), hold-to-cough-mute, and `atexit`/`WM_ENDSESSION` key-release guards.
- **Synthesized Audio Cues & Click-Through HUD:** Built-in 48 kHz stereo PCM chimes (custom `.wav` optional) and an optional translucent premultiplied-ARGB corner HUD pill (`Off` / `Muted Only` / `Always`).
- **XLR-Safe WASAPI Capture:** Event-driven MMCSS (`Pro Audio`) capture with `AutoMax` / `Left Ch1` / `Right Ch2` downmix and automatic USB hot-swap recovery.

## Measured Footprint (x64 Release)
- **Standalone binary:** `~298 KB` (`open-mic.exe`, zero external runtime DLLs)
- **Live tray memory:** `~0.5 MB` Working Set (`~2.3 MB` Private)
- **DSP CPU load:** `~1.8 µs/frame` (`~0.018%` of 1 CPU core at 48 kHz / 10 ms frames)

## Deadlock Quick Setup
1. Launch `open-mic.exe` and keep **Game PTT Key** set to `F13` (default) and **Mute Toggle Key** set to `V` (default, swallowed in-game).
2. Open Deadlock → **Settings → Audio → Push-to-Talk**, click the bind slot, then click **Bind in Game (3s)** in OpenMic Studio — OpenMic taps `F13` after the 3-second countdown.
3. Click **Auto-Calibrate (3s)** while silent in your room to set open/close thresholds automatically, then minimize (`_`) the Studio window to leave OpenMic in the system tray (Close `X` quits OpenMic completely by default, or enable **Close to Tray**).

## Build & Test
Requires CMake 3.20+ and Visual Studio 2022 (`x64` C++ toolset):
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## CLI Modes
```powershell
.\build\Release\open-mic.exe --minimized                      # Start directly in system tray (--tray alias)
.\build\Release\open-mic.exe --toggle-mute                    # Toggle mute on running instance via IPC event
.\build\Release\open-mic.exe --self-test | Out-String         # Run dry-run health, CPU & RAM benchmark
.\build\Release\open-mic.exe --render-preview .\preview | Out-Null  # Export headless Studio & HUD PNGs
```
